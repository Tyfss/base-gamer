#pragma once
// Qualidade adaptativa: decide o bitrate do vídeo a partir dos boletins de rede do celular.
//
// Ideia: o "tempo de rede" de cada quadro tem um piso (Wi-Fi livre). Quando ele sobe acima desse
// piso, é sinal de fila se formando no roteador/Wi-Fi -> baixamos o bitrate antes de travar.
// Perda de quadros -> baixamos mais forte. Rede calma por alguns segundos -> sobe aos poucos.
#include <cstdint>
#include <deque>
#include <utility>

namespace bg {

struct NetReport {
    int framesLost = 0;
    int framesReceived = 0;
    double avgNetMs = 0;
    double minNetMs = 0;
    double maxNetMs = 0;
};

class RateController {
public:
    RateController(double maxMbps, double minMbps) : max_(maxMbps), min_(minMbps), cur_(maxMbps) {}

    double current() const { return cur_; }
    // Chamado quando um celular conecta: os primeiros segundos não são avaliados.
    void onNewClient(uint64_t nowUs) { ignoreUntilUs_ = nowUs + 3'000'000; window_.clear(); }
    const char* lastReason() const { return reason_; }
    // Muda o teto (ex.: celular pela internet usa um teto menor que em casa).
    void setMax(double m) {
        max_ = m;
        if (cur_ > m) cur_ = m;
        if (min_ > m) min_ = m;
    }

    // Retorna o novo bitrate (Mbps) se mudou, ou 0 se continua igual.
    double onReport(const NetReport& r, uint64_t nowUs) {
        if (r.framesReceived == 0 && r.framesLost == 0) return 0;  // tela parada: nada a avaliar
        if (nowUs < ignoreUntilUs_) return 0;                      // começo da conexão: keyframe inicial
        if (r.avgNetMs <= 0 && r.framesLost == 0) return 0;        // só quadros grandes nesta janela

        // Piso do tempo de rede nos últimos 10 s (o "Wi-Fi livre").
        if (r.avgNetMs > 0) window_.push_back({nowUs, r.minNetMs});
        while (!window_.empty() && nowUs - window_.front().first > 10'000'000) window_.pop_front();
        double base = 1e9;
        for (auto& w : window_) base = w.second < base ? w.second : base;
        if (base > 1e8) base = r.avgNetMs;
        double queueMs = r.avgNetMs - base;

        bool lost = r.framesLost > 0;
        bool congested = lost || queueMs > QUEUE_HIGH_MS;
        if (congested) {
            lastCongestionUs_ = nowUs;
            if (nowUs - lastChangeUs_ >= 400'000 && cur_ > min_) {
                cur_ *= lost ? 0.70 : 0.85;
                if (cur_ < min_) cur_ = min_;
                lastChangeUs_ = nowUs;
                reason_ = lost ? "quadros perdidos" : "fila na rede";
                return cur_;
            }
            return 0;
        }
        if (cur_ < max_ && queueMs < QUEUE_LOW_MS && nowUs - lastCongestionUs_ >= 3'000'000 &&
            nowUs - lastChangeUs_ >= 700'000) {
            cur_ *= 1.10;
            if (cur_ > max_) cur_ = max_;
            lastChangeUs_ = nowUs;
            reason_ = "rede estavel";
            return cur_;
        }
        return 0;
    }

private:
    static constexpr double QUEUE_HIGH_MS = 8.0;  // atraso extra que indica fila
    static constexpr double QUEUE_LOW_MS = 4.0;   // abaixo disso a rede está folgada

    double max_, min_, cur_;
    std::deque<std::pair<uint64_t, double>> window_;
    uint64_t lastChangeUs_ = 0;
    uint64_t lastCongestionUs_ = 0;
    uint64_t ignoreUntilUs_ = 0;
    const char* reason_ = "";
};

}  // namespace bg
