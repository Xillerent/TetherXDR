import Foundation
import AVFoundation
import AudioToolbox

/// Low-latency lock-free 48kHz 16-bit stereo PCM audio output via AudioUnit RemoteIO.
final class LowLatencyAudioPlayer {
    private var audioUnit: AudioComponentInstance?
    private let ringCapacityBytes = 48000 * 4 * 1 // 1 second ring capacity
    private var ringBuffer: UnsafeMutablePointer<UInt8>
    private var readIdx: Int = 0
    private var writeIdx: Int = 0
    private let lock = NSLock()
    // Lifecycle calls can come from the network queue and from UIKit. The
    // real-time render callback uses only the short-lived ring-buffer lock.
    private let lifecycleLock = NSLock()
    private var isRunning = false

    // Keep latency around ~12ms (~2304 bytes @ 48kHz stereo 16-bit)
    private let maxBufferedBytes = 48000 * 4 / 25 // 40ms ceiling before trimming drift

    init() {
        ringBuffer = UnsafeMutablePointer<UInt8>.allocate(capacity: ringCapacityBytes)
        ringBuffer.initialize(repeating: 0, count: ringCapacityBytes)
    }

    deinit {
        stop()
        ringBuffer.deallocate()
    }

    private func start() {
        guard !isRunning else { return }

        let session = AVAudioSession.sharedInstance()
        try? session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
        try? session.setPreferredSampleRate(48000)
        try? session.setPreferredIOBufferDuration(0.005) // 5ms hardware buffer
        try? session.setActive(true)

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
                let player = Unmanaged<LowLatencyAudioPlayer>.fromOpaque(inRefCon).takeUnretainedValue()
                return player.renderAudio(numFrames: inNumberFrames, ioData: ioData)
            },
            inputProcRefCon: Unmanaged.passUnretained(self).toOpaque()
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
        lifecycleLock.lock()
        defer { lifecycleLock.unlock() }
        guard isRunning, let au = audioUnit else { return }
        AudioOutputUnitStop(au)
        AudioUnitUninitialize(au)
        AudioComponentInstanceDispose(au)
        audioUnit = nil
        isRunning = false
        lock.lock()
        readIdx = 0
        writeIdx = 0
        lock.unlock()
    }

    func enqueuePCM(_ data: Data) {
        lifecycleLock.lock()
        defer { lifecycleLock.unlock() }
        guard !data.isEmpty else { return }
        if !isRunning { start() }
        guard isRunning else { return }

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
            let count = min(data.count, ringCapacityBytes - 1)
            let firstPart = min(count, ringCapacityBytes - writeIdx)
            ringBuffer.advanced(by: writeIdx).update(from: src, count: firstPart)
            if count > firstPart {
                ringBuffer.update(from: src.advanced(by: firstPart), count: count - firstPart)
            }
            writeIdx = (writeIdx + count) % ringCapacityBytes
        }
    }

    private func availableBytesLocked() -> Int {
        let diff = writeIdx - readIdx
        return diff >= 0 ? diff : (diff + ringCapacityBytes)
    }

    private func renderAudio(numFrames: UInt32, ioData: UnsafeMutablePointer<AudioBufferList>?) -> OSStatus {
        guard let bufferList = ioData else { return noErr }
        let bytesNeeded = Int(numFrames) * 4
        let outBuf = bufferList.pointee.mBuffers
        guard let dst = outBuf.mData?.assumingMemoryBound(to: UInt8.self) else { return noErr }

        lock.lock()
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
