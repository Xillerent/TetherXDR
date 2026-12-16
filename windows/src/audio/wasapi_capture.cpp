#include "audio/wasapi_capture.h"
#include "core/logger.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <wrl/client.h>
#include <vector>
#include <cstring>

namespace tetherxdr {

using Microsoft::WRL::ComPtr;

WasapiLoopbackCapture::~WasapiLoopbackCapture() {
    Stop();
}

bool WasapiLoopbackCapture::Start(AudioCallback cb) {
    if (running_.load()) return true;
    if (thread_.joinable()) thread_.join();
    callback_ = std::move(cb);
    running_.store(true);
    thread_ = std::thread(&WasapiLoopbackCapture::CaptureThread, this);
    return true;
}

void WasapiLoopbackCapture::Stop() {
    running_.store(false);
    if (thread_.joinable()) {
        thread_.join();
    }
}

void WasapiLoopbackCapture::CaptureThread() {
    HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    DWORD taskIdx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> audioClient;
    ComPtr<IAudioCaptureClient> captureClient;

    do {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) break;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) break;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(audioClient.GetAddressOf())))) break;

        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = 2;
        wf.nSamplesPerSec = 48000;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = wf.nChannels * (wf.wBitsPerSample / 8);
        wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

        // 10ms buffer duration; AUTOCONVERTPCM guarantees clean 48kHz 16-bit stereo regardless of host audio endpoint format
        REFERENCE_TIME hnsBufDuration = 10 * 10000;
        DWORD streamFlags = AUDCLNT_STREAMFLAGS_LOOPBACK |
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

        HRESULT hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, hnsBufDuration, 0, &wf, nullptr);
        if (FAILED(hr)) {
            TXDR_LOG_WARN("WASAPI Loopback Initialize failed hr=" + std::to_string(hr));
            break;
        }

        if (FAILED(audioClient->GetService(IID_PPV_ARGS(&captureClient)))) break;
        if (FAILED(audioClient->Start())) break;

        TXDR_LOG_INFO("WASAPI 48kHz 16-bit Stereo PCM Loopback started (0 ms codec delay).");
        uint32_t seq = 1;
        std::vector<uint8_t> silenceBuf;

        while (running_.load()) {
            UINT32 nextPacketFrames = 0;
            if (FAILED(captureClient->GetNextPacketSize(&nextPacketFrames))) break;

            if (nextPacketFrames == 0) {
                Sleep(3);
                continue;
            }

            while (nextPacketFrames > 0 && running_.load()) {
                BYTE* data = nullptr;
                UINT32 numFrames = 0;
                DWORD flags = 0;
                if (FAILED(captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr))) {
                    break;
                }

                uint32_t byteSize = numFrames * wf.nBlockAlign;
                AudioPacketMeta meta{};
                meta.sample_rate = 48000;
                meta.channels = 2;
                meta.bits_per_sample = 16;
                meta.codec = 0; // Raw PCM
                meta.frame_samples = static_cast<uint16_t>(numFrames);
                meta.sequence = seq++;

                if (callback_ && byteSize > 0) {
                    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                        if (silenceBuf.size() < byteSize) silenceBuf.assign(byteSize, 0);
                        callback_(meta, silenceBuf.data(), byteSize);
                    } else {
                        callback_(meta, reinterpret_cast<const uint8_t*>(data), byteSize);
                    }
                }

                captureClient->ReleaseBuffer(numFrames);
                if (FAILED(captureClient->GetNextPacketSize(&nextPacketFrames))) break;
            }
        }

        audioClient->Stop();
    } while (false);

    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    if (SUCCEEDED(coHr)) CoUninitialize();
    running_.store(false);
    TXDR_LOG_INFO("WASAPI Loopback stopped.");
}

} // namespace tetherxdr
