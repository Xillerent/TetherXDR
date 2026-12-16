import Foundation
import AVFoundation
import AudioToolbox

/// Low-latency lock-free 48kHz 16-bit stereo PCM audio output via AudioUnit RemoteIO.
final class LowLatencyAudioPlayer {
    private var audioUnit: AudioComponentInstance?
    private let ring = AudioRenderRing()
    // AudioUnit lifecycle and producer writes are serialized off the network queue.
    private let lifecycleQueue = DispatchQueue(label: "com.tetherxdr.audio.lifecycle", qos: .userInitiated)
    private let lifecycleKey = DispatchSpecificKey<UInt8>()
    private var isRunning = false

    init() {
        lifecycleQueue.setSpecific(key: lifecycleKey, value: 1)
    }

    deinit {
        if DispatchQueue.getSpecific(key: lifecycleKey) != nil { stopOnQueue() }
        else { lifecycleQueue.sync { stopOnQueue() } }
    }

    private func start() {
        guard !isRunning else { return }

        let session = AVAudioSession.sharedInstance()
        try? session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
        try? session.setPreferredSampleRate(48000)
        try? session.setPreferredIOBufferDuration(0.005) // 5ms hardware buffer
        try? session.setActive(true)
        defer {
            if !isRunning { try? session.setActive(false, options: [.notifyOthersOnDeactivation]) }
        }

        var desc = AudioComponentDescription(
            componentType: kAudioUnitType_Output,
            componentSubType: kAudioUnitSubType_RemoteIO,
            componentManufacturer: kAudioUnitManufacturer_Apple,
            componentFlags: 0,
            componentFlagsMask: 0
        )

        guard let comp = AudioComponentFindNext(nil, &desc) else { return }
        var unit: AudioComponentInstance?
        guard AudioComponentInstanceNew(comp, &unit) == noErr, let au = unit else { return }

        var streamFormat = AudioStreamBasicDescription(
            mSampleRate: 48000,
            mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
            mBytesPerPacket: 4,
            mFramesPerPacket: 1,
            mBytesPerFrame: 4,
            mChannelsPerFrame: 2,
            mBitsPerChannel: 16,
            mReserved: 0
        )

        let formatStatus = AudioUnitSetProperty(
            au,
            kAudioUnitProperty_StreamFormat,
            kAudioUnitScope_Input,
            0,
            &streamFormat,
            UInt32(MemoryLayout<AudioStreamBasicDescription>.size)
        )

        var cb = AURenderCallbackStruct(
            inputProc: { inRefCon, _, _, _, inNumberFrames, ioData in
                let ring = Unmanaged<AudioRenderRing>.fromOpaque(inRefCon).takeUnretainedValue()
                return ring.renderAudio(numFrames: inNumberFrames, ioData: ioData)
            },
            inputProcRefCon: Unmanaged.passUnretained(ring).toOpaque()
        )

        let callbackStatus = AudioUnitSetProperty(
            au,
            kAudioUnitProperty_SetRenderCallback,
            kAudioUnitScope_Input,
            0,
            &cb,
            UInt32(MemoryLayout<AURenderCallbackStruct>.size)
        )

        if formatStatus == noErr && callbackStatus == noErr && AudioUnitInitialize(au) == noErr && AudioOutputUnitStart(au) == noErr {
            audioUnit = au
            isRunning = true
        } else {
            AudioComponentInstanceDispose(au)
        }
    }

    func stop() {
        lifecycleQueue.async { [weak self] in self?.stopOnQueue() }
    }

    private func stopOnQueue() {
        guard isRunning, let au = audioUnit else { return }
        AudioOutputUnitStop(au)
        AudioUnitUninitialize(au)
        AudioComponentInstanceDispose(au)
        audioUnit = nil
        isRunning = false
        ring.clear()
        try? AVAudioSession.sharedInstance().setActive(false, options: [.notifyOthersOnDeactivation])
    }

    func enqueuePCM(_ data: Data) {
        guard !data.isEmpty else { return }
        lifecycleQueue.async { [weak self] in self?.enqueueOnQueue(data) }
    }

    private func enqueueOnQueue(_ data: Data) {
        if !isRunning { start() }
        guard isRunning else { return }

        ring.append(data)
    }
}

private final class AudioRenderRing {
    private let ringCapacityBytes = 48000 * 4
    private let maxBufferedBytes = 48000 * 4 / 25
    private let ringBuffer: UnsafeMutablePointer<UInt8>
    private var readIdx = 0
    private var writeIdx = 0
    private let lock = NSLock()

    init() {
        ringBuffer = .allocate(capacity: 48000 * 4)
        ringBuffer.initialize(repeating: 0, count: 48000 * 4)
    }

    deinit {
        ringBuffer.deinitialize(count: ringCapacityBytes)
        ringBuffer.deallocate()
    }

    func clear() {
        lock.lock()
        readIdx = 0
        writeIdx = 0
        lock.unlock()
    }

    func append(_ data: Data) {
        lock.lock()
        defer { lock.unlock() }

        let avail = availableBytesLocked()
        if avail + data.count > maxBufferedBytes {
            // Trim excess old audio to prevent latency buildup
            let targetKeep = 48000 * 4 / 100 // keep ~10ms
            let drop = max(0, avail - targetKeep)
            readIdx = (readIdx + drop) % ringCapacityBytes
        }

        data.withUnsafeBytes { raw in
            guard let src = raw.bindMemory(to: UInt8.self).baseAddress else { return }
            let count = min(data.count, maxBufferedBytes) & ~3
            let source = src.advanced(by: data.count - count)
            let firstPart = min(count, ringCapacityBytes - writeIdx)
            ringBuffer.advanced(by: writeIdx).update(from: source, count: firstPart)
            if count > firstPart {
                ringBuffer.update(from: source.advanced(by: firstPart), count: count - firstPart)
            }
            writeIdx = (writeIdx + count) % ringCapacityBytes
        }
    }

    private func availableBytesLocked() -> Int {
        let diff = writeIdx - readIdx
        return diff >= 0 ? diff : (diff + ringCapacityBytes)
    }

    func renderAudio(numFrames: UInt32, ioData: UnsafeMutablePointer<AudioBufferList>?) -> OSStatus {
        guard let bufferList = ioData else { return noErr }
        let outBuf = bufferList.pointee.mBuffers
        let bytesNeeded = min(Int(numFrames) * 4, Int(outBuf.mDataByteSize))
        guard let dst = outBuf.mData?.assumingMemoryBound(to: UInt8.self) else { return noErr }

        // The real-time thread must never wait for the producer.
        guard lock.try() else {
            memset(dst, 0, bytesNeeded)
            return noErr
        }
        let avail = availableBytesLocked()
        let toCopy = min(bytesNeeded, avail)
        if toCopy > 0 {
            let firstPart = min(toCopy, ringCapacityBytes - readIdx)
            dst.update(from: ringBuffer.advanced(by: readIdx), count: firstPart)
            if toCopy > firstPart {
                dst.advanced(by: firstPart).update(from: ringBuffer, count: toCopy - firstPart)
            }
            readIdx = (readIdx + toCopy) % ringCapacityBytes
        }
        lock.unlock()

        if toCopy < bytesNeeded {
            memset(dst.advanced(by: toCopy), 0, bytesNeeded - toCopy)
        }
        return noErr
    }
}
