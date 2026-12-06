#pragma once
// Captura o som que está saindo no PC (o mesmo que iria para as caixas/fone) usando o
// "loopback" do WASAPI, e entrega pedaços de 5 ms em PCM 16 bits estéreo.
#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

namespace bg {

class AudioCapture {
public:
    // Recebe: amostras intercaladas (L R L R...), quantidade de frames, taxa (Hz) e momento da captura.
    using Sink = std::function<void(const int16_t* pcm, int frames, int sampleRate, uint64_t captureUs)>;

    ~AudioCapture();
    void start(Sink sink);
    void stop();

private:
    void run();
    bool captureSession();  // uma sessão com o dispositivo de som atual; false = erro

    Sink sink_;
    std::thread thread_;
    std::atomic<bool> running_{false};
};

}  // namespace bg
