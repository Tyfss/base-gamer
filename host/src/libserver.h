#pragma once
// Atende os pedidos da biblioteca de jogos vindos do celular (lista, capas, abrir, fechar)
// numa thread própria, para não atrasar a rede nem o vídeo.
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace bg {

class UdpServer;

class LibraryServer {
public:
    explicit LibraryServer(UdpServer& server);
    ~LibraryServer();
    // Chamado pela thread de rede: só enfileira.
    void enqueue(uint8_t type, const std::string& id);

private:
    void loop();
    void sendList();
    void sendCover(const std::string& id);

    UdpServer& server_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::pair<uint8_t, std::string>> queue_;
    bool running_ = true;
    unsigned long long lastScanMs_ = 0;
};

}  // namespace bg
