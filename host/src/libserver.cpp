#include "libserver.h"
#include <winsock2.h>
#include <windows.h>
#include <cstring>
#include <vector>
#include "library.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "power.h"

namespace bg {

LibraryServer::LibraryServer(UdpServer& server) : server_(server) {
    thread_ = std::thread([this] { loop(); });
}

LibraryServer::~LibraryServer() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void LibraryServer::enqueue(uint8_t type, const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Pedidos repetidos (o celular reenvia se algo se perder) não precisam entrar duas vezes na fila.
        for (auto& q : queue_)
            if (q.first == type && q.second == id) return;
        if (queue_.size() > 200) return;
        queue_.push_back({type, id});
    }
    cv_.notify_all();
}

void LibraryServer::loop() {
    for (;;) {
        std::pair<uint8_t, std::string> job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
            if (!running_) return;
            job = queue_.front();
            queue_.pop_front();
        }
        switch (job.first) {
            case MSG_LIB_REQUEST: sendList(); break;
            case MSG_COVER_REQUEST: sendCover(job.second); break;
            case MSG_LAUNCH: {
                std::string err;
                bool ok = Library::get().launch(job.second, err);
                std::vector<uint8_t> p(2 + err.size());
                p[0] = MSG_LAUNCH_RESULT;
                p[1] = ok ? 0 : 1;
                std::memcpy(p.data() + 2, err.data(), err.size());
                for (int i = 0; i < 3; i++) server_.sendLib(p.data(), (int)p.size());  // 3x: UDP pode perder
                break;
            }
            case MSG_CLOSE_GAME: Library::get().close(job.second); break;
            case MSG_FOCUS_GAME: Library::get().focus(job.second); break;
            case MSG_KEYS: Library::get().sendKeys(job.second); break;
            case MSG_POWER: powerAction(job.second); break;
        }
    }
}

static uint32_t fnv(const std::vector<uint8_t>& b) {
    uint32_t h = 2166136261u;
    for (uint8_t c : b) { h ^= c; h *= 16777619u; }
    return h;
}

void LibraryServer::sendList() {
    auto& lib = Library::get();
    unsigned long long now = GetTickCount64();
    if (now - lastScanMs_ > 30000) {  // procura jogos novos no máximo a cada 30 s
        lib.rescan();
        lastScanMs_ = now;
    }
    // Uma linha por jogo: id <TAB> nome <TAB> origem <TAB> "tamanho-soma" da capa (vazio = sem capa).
    // O celular guarda as capas e só pede as que mudaram.
    std::string text;
    for (auto& g : lib.games()) {
        auto c = lib.cover(g.id);
        char key[32] = "";
        if (!c.empty()) std::snprintf(key, sizeof(key), "%u-%08x", (unsigned)c.size(), fnv(c));
        std::string name = g.name;
        for (auto& ch : name)
            if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
        text += g.id + "\t" + name + "\t" + g.source + "\t" + key + "\n";
    }
    int total = text.empty() ? 1 : (int)((text.size() + LIB_CHUNK - 1) / LIB_CHUNK);
    uint8_t p[5 + LIB_CHUNK];
    for (int i = 0; i < total; i++) {
        size_t off = (size_t)i * LIB_CHUNK;
        size_t len = off < text.size() ? (text.size() - off < (size_t)LIB_CHUNK ? text.size() - off : (size_t)LIB_CHUNK) : 0;
        p[0] = MSG_LIB_LIST;
        put16(p + 1, (uint16_t)i);
        put16(p + 3, (uint16_t)total);
        if (len) std::memcpy(p + 5, text.data() + off, len);
        server_.sendLib(p, (int)(5 + len));
    }
}

void LibraryServer::sendCover(const std::string& id) {
    auto bytes = Library::get().cover(id);
    if (bytes.empty() || id.size() > 200) return;
    int idLen = (int)id.size();
    int head = 2 + idLen + 8;
    int chunk = LIB_CHUNK - head + 5;
    int total = (int)((bytes.size() + chunk - 1) / chunk);
    if (total > 0xFFFF) return;
    std::vector<uint8_t> p(head + chunk);
    for (int i = 0; i < total; i++) {
        size_t off = (size_t)i * chunk;
        size_t len = bytes.size() - off < (size_t)chunk ? bytes.size() - off : (size_t)chunk;
        p[0] = MSG_COVER;
        p[1] = (uint8_t)idLen;
        std::memcpy(p.data() + 2, id.data(), idLen);
        put16(p.data() + 2 + idLen, (uint16_t)i);
        put16(p.data() + 4 + idLen, (uint16_t)total);
        put32(p.data() + 6 + idLen, (uint32_t)bytes.size());
        std::memcpy(p.data() + head, bytes.data() + off, len);
        server_.sendLib(p.data(), (int)(head + len));
        if (i % 8 == 7) Sleep(1);  // ritmo: não atrapalhar o vídeo nem estourar o Wi-Fi
    }
}

}  // namespace bg
