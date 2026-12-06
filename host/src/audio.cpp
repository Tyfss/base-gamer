#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <endpointvolume.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "audio.h"
#include "log.h"
#include "clock.h"

using Microsoft::WRL::ComPtr;

namespace bg {

AudioCapture::~AudioCapture() { stop(); }

void AudioCapture::start(Sink sink) {
    sink_ = std::move(sink);
    running_ = true;
    thread_ = std::thread([this] { run(); });
}

void AudioCapture::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void AudioCapture::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (running_) {
        if (!captureSession()) {
            // Sem dispositivo de som ou erro: tenta de novo daqui a pouco.
            for (int i = 0; i < 20 && running_; i++) Sleep(100);
        }
    }
    CoUninitialize();
}

static std::wstring defaultDeviceId(IMMDeviceEnumerator* en) {
    ComPtr<IMMDevice> dev;
    if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, dev.GetAddressOf()))) return L"";
    LPWSTR id = nullptr;
    std::wstring result;
    if (SUCCEEDED(dev->GetId(&id)) && id) {
        result = id;
        CoTaskMemFree(id);
    }
    return result;
}

bool AudioCapture::captureSession() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                (void**)enumerator.GetAddressOf())))
        return false;
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf()))) return false;
    std::wstring deviceId = defaultDeviceId(enumerator.Get());

    ComPtr<IAudioClient> client;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)client.GetAddressOf())))
        return false;

    WAVEFORMATEX* fmt = nullptr;
    if (FAILED(client->GetMixFormat(&fmt)) || !fmt) return false;

    // Loopback = "escutar" o que está saindo no dispositivo de som. Buffer interno de 20 ms.
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 200000, 0, fmt, nullptr);
    if (FAILED(hr)) {
        logf("[audio] Falha ao iniciar a captura de som (0x%08lx)\n", (unsigned long)hr);
        CoTaskMemFree(fmt);
        return false;
    }
    ComPtr<IAudioCaptureClient> capture;
    if (FAILED(client->GetService(__uuidof(IAudioCaptureClient), (void**)capture.GetAddressOf()))) {
        CoTaskMemFree(fmt);
        return false;
    }

    const int channels = fmt->nChannels;
    const int rate = (int)fmt->nSamplesPerSec;
    const int bits = fmt->wBitsPerSample;
    const int blockAlign = fmt->nBlockAlign;
    bool isFloat = fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        auto* ext = (WAVEFORMATEXTENSIBLE*)fmt;
        isFloat = IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
    }
    CoTaskMemFree(fmt);

    // Pedaços de 5 ms (240 frames a 48 kHz), limitados para caber num pacote UDP.
    int chunkFrames = rate / 200;
    if (chunkFrames > 288) chunkFrames = 288;
    if (chunkFrames < 1) chunkFrames = 1;

    logf("[audio] Capturando o som do PC: %d Hz, %d canais, %d bits%s (enviado em pedacos de %.1f ms)\n",
                rate, channels, bits, isFloat ? " float" : "", chunkFrames * 1000.0 / rate);

    // Converte uma amostra do formato do Windows para float (-1..1).
    auto sampleToFloat = [&](const BYTE* p) -> float {
        if (isFloat && bits == 32) { float v; std::memcpy(&v, p, 4); return v; }
        if (bits == 16) { int16_t v; std::memcpy(&v, p, 2); return v / 32768.f; }
        if (bits == 24) { int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24); return v / 2147483648.f; }
        if (bits == 32) { int32_t v; std::memcpy(&v, p, 4); return v / 2147483648.f; }
        return 0.f;
    };
    auto toInt16 = [](float v) -> int16_t {
        if (v > 1.f) v = 1.f;
        if (v < -1.f) v = -1.f;
        return (int16_t)(v * 32767.f);
    };

    // O som capturado já vem com o volume do Windows aplicado. Para o volume do celular não depender
    // do volume do PC, desfazemos esse volume (ex.: PC em 20% -> som 5x mais alto antes de enviar).
    ComPtr<IAudioEndpointVolume> endpointVolume;
    device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)endpointVolume.GetAddressOf());
    float gain = 1.f;
    int lastPercent = -1;
    auto updateGain = [&]() {
        if (!endpointVolume) return;
        float scalar = 1.f, db = 0.f;
        BOOL muted = FALSE;
        endpointVolume->GetMasterVolumeLevelScalar(&scalar);  // o número que o Windows mostra (curva "de ouvido")
        endpointVolume->GetMasterVolumeLevel(&db);            // a atenuação real, em decibéis
        endpointVolume->GetMute(&muted);
        int percent = (int)(scalar * 100 + 0.5f);
        // Ganho real = desfazer a atenuação em dB (limite de x300 para não explodir o ruído).
        float g = std::pow(10.f, -db / 20.f);
        if (g > 300.f) g = 300.f;
        if (g < 1.f) g = 1.f;
        if (muted || scalar < 0.02f) gain = 1.f;
        else gain = g;
        if ((muted ? -2 : percent) != lastPercent) {  // só avisa quando muda
            if (muted) logf("[audio] O PC esta MUDO: o celular tambem fica sem som. Abaixe o volume em vez de silenciar.\n");
            else if (scalar < 0.02f) logf("[audio] Volume do PC em %d%%: baixo demais para compensar. Deixe em pelo menos 2%%.\n", percent);
            else logf("[audio] Volume do PC em %d%% (%.1f dB) -> som do celular ajustado (x%.1f).\n", percent, db, gain);
            lastPercent = muted ? -2 : percent;
        }
    };
    updateGain();

    const int bytesPerSample = bits / 8;

    std::vector<int16_t> pending;  // estéreo intercalado
    pending.reserve(rate);

    client->Start();
    uint64_t lastDeviceCheck = nowUs();
    bool ok = true;
    while (running_) {
        Sleep(2);
        UINT32 packetFrames = 0;
        hr = capture->GetNextPacketSize(&packetFrames);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) break;  // dispositivo trocado/removido: recomeça
        if (FAILED(hr)) { ok = false; break; }

        while (packetFrames > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
            if (FAILED(hr)) break;
            bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            for (UINT32 f = 0; f < frames; f++) {
                int16_t l = 0, r = 0;
                if (!silent) {
                    const BYTE* frame = data + (size_t)f * blockAlign;
                    float lf = sampleToFloat(frame) * gain;
                    float rf = channels > 1 ? sampleToFloat(frame + bytesPerSample) * gain : lf;
                    l = toInt16(lf);
                    r = toInt16(rf);
                }
                pending.push_back(l);
                pending.push_back(r);
            }
            capture->ReleaseBuffer(frames);

            size_t chunkSamples = (size_t)chunkFrames * 2;
            size_t offset = 0;
            uint64_t now = nowUs();
            while (pending.size() - offset >= chunkSamples) {
                if (sink_) sink_(pending.data() + offset, chunkFrames, rate, now);
                offset += chunkSamples;
            }
            if (offset) pending.erase(pending.begin(), pending.begin() + offset);

            if (FAILED(capture->GetNextPacketSize(&packetFrames))) break;
        }

        // A cada 1 s: atualiza a compensação de volume e confere se o dispositivo de som padrão mudou.
        uint64_t now = nowUs();
        if (now - lastDeviceCheck > 1000000) {
            lastDeviceCheck = now;
            updateGain();
            if (defaultDeviceId(enumerator.Get()) != deviceId) {
                logf("[audio] O dispositivo de som do PC mudou, reiniciando a captura.\n");
                break;
            }
        }
    }
    client->Stop();
    return ok;
}

}  // namespace bg
