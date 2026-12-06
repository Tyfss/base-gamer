#pragma once
// Cursor do mouse para o modo mouse do celular.
// A captura da tela (Desktop Duplication) NÃO inclui o cursor. Por isso o PC manda a posição (até ~250 vezes/s)
// e o desenho do cursor (uma vez por desenho, quando o celular pede), e o celular desenha por cima do vídeo.
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace bg {

class UdpServer;

class CursorServer {
public:
    // Área da tela transmitida dentro da área de trabalho do Windows.
    CursorServer(UdpServer& server, int left, int top, int width, int height);
    ~CursorServer();
    // Chamado pela thread de rede: o celular não tem o desenho [id]. Só enfileira.
    void requestShape(uint32_t id);
    // A tela transmitida mudou (outro monitor).
    void setRect(int left, int top, int width, int height) {
        left_ = left; top_ = top; w_ = width > 1 ? width : 2; h_ = height > 1 ? height : 2;
    }

private:
    struct Shape {
        int w = 0, h = 0, hx = 0, hy = 0;
        std::vector<uint8_t> bgra;
    };
    void loop();
    uint32_t shapeFor(HCURSOR c);
    static bool rasterize(HCURSOR c, Shape& out);
    void sendShape(uint32_t id);

    UdpServer& server_;
    std::atomic<int> left_, top_, w_, h_;
    std::thread thread_;
    std::atomic<bool> running_{true};
    std::mutex reqMutex_;
    std::vector<uint32_t> requests_;
    std::map<HCURSOR, uint32_t> idByHandle_;
    std::map<uint32_t, Shape> shapes_;
};

}  // namespace bg
