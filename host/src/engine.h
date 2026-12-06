#pragma once
// O "motor" do Base Gamer Host: captura, encode, rede, áudio e controle.
// Roda numa thread separada; a janela só lê o status e pede para reiniciar quando as configurações mudam.
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include "config.h"

namespace bg {

struct HostStatus {
    std::mutex mutex;
    bool running = false;
    bool clientConnected = false;
    std::string clientName;
    std::string error;            // erro grave (ex.: placa sem encoder)
    double fps = 0, mbps = 0, encodeMs = 0, bitrateTarget = 0;
    std::string codec;
    std::string encoderName;  // ex.: "AMD AMF"
    std::string gpuName, cpuName;
    std::string controlMode;      // "Controle Xbox virtual" / "Teclado"
    std::vector<std::string> monitors;  // nomes para a lista de monitores
    int monitorInUse = -1;
};

void runEngine(const Config& cfg, std::atomic<bool>& stop, HostStatus& status);

}  // namespace bg
