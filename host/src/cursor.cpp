#include "cursor.h"
#include "clock.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include <algorithm>
#include <cstring>

namespace bg {

CursorServer::CursorServer(UdpServer& server, int left, int top, int width, int height)
    : server_(server), left_(left), top_(top), w_(width > 1 ? width : 2), h_(height > 1 ? height : 2) {
    thread_ = std::thread([this] { loop(); });
}

CursorServer::~CursorServer() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void CursorServer::requestShape(uint32_t id) {
    std::lock_guard<std::mutex> lock(reqMutex_);
    if (requests_.size() < 16 && std::find(requests_.begin(), requests_.end(), id) == requests_.end())
        requests_.push_back(id);
}

void CursorServer::loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    bool active = false;
    uint8_t lastMsg[10] = {};
    uint64_t lastSendUs = 0;
    while (running_) {
        if (!server_.clientWantsCursor()) {
            if (active) {
                active = false;
                std::lock_guard<std::mutex> lock(reqMutex_);
                requests_.clear();
            }
            Sleep(50);
            continue;
        }
        if (!active) {
            active = true;
            lastSendUs = 0;
        }

        CURSORINFO ci{};
        ci.cbSize = sizeof(ci);
        uint8_t msg[10] = {};
        msg[0] = MSG_CURSOR_POS;
        if (GetCursorInfo(&ci)) {
            bool visible = (ci.flags & CURSOR_SHOWING) != 0 && ci.hCursor != nullptr;
            int x = ci.ptScreenPos.x - left_, y = ci.ptScreenPos.y - top_;
            if (x < 0 || y < 0 || x >= w_ || y >= h_) visible = false;  // está em outro monitor
            uint32_t id = visible ? shapeFor(ci.hCursor) : 0;
            if (id == 0) visible = false;
            msg[1] = visible ? 1 : 0;
            put32(msg + 2, id);
            put16(msg + 6, (uint16_t)std::clamp(x * 65535 / (w_ - 1), 0, 65535));
            put16(msg + 8, (uint16_t)std::clamp(y * 65535 / (h_ - 1), 0, 65535));
        }
        uint64_t now = nowUs();
        // Manda quando muda; parado, repete a cada 250 ms (um pacote perdido não deixa o cursor no lugar errado).
        if (std::memcmp(msg, lastMsg, sizeof(msg)) != 0 || now - lastSendUs > 250'000) {
            server_.sendLib(msg, sizeof(msg));
            std::memcpy(lastMsg, msg, sizeof(msg));
            lastSendUs = now;
        }

        std::vector<uint32_t> req;
        {
            std::lock_guard<std::mutex> lock(reqMutex_);
            req.swap(requests_);
        }
        for (uint32_t id : req) sendShape(id);
        Sleep(4);
    }
}

uint32_t CursorServer::shapeFor(HCURSOR c) {
    auto it = idByHandle_.find(c);
    if (it != idByHandle_.end()) return it->second;
    Shape s;
    if (!rasterize(c, s)) return 0;
    // id = "impressão digital" do desenho: o mesmo cursor tem o mesmo id sempre (o celular guarda os que já viu).
    uint32_t h = 2166136261u;
    auto mix = [&h](uint8_t b) { h = (h ^ b) * 16777619u; };
    mix((uint8_t)s.w); mix((uint8_t)s.h); mix((uint8_t)s.hx); mix((uint8_t)s.hy);
    for (uint8_t b : s.bgra) mix(b);
    if (h == 0) h = 1;
    if (idByHandle_.size() > 64) idByHandle_.clear();
    if (shapes_.size() > 64) shapes_.clear();
    idByHandle_[c] = h;
    shapes_[h] = std::move(s);
    return h;
}

// Desenha o cursor em fundo preto e em fundo branco: a diferença dá a transparência de cada ponto.
// Pontos que "invertem" a cor (cursor de texto antigo) viram brancos com contorno preto.
bool CursorServer::rasterize(HCURSOR c, Shape& out) {
    ICONINFO ii{};
    if (!GetIconInfo(c, &ii)) return false;
    BITMAP bm{};
    int w = 0, h = 0;
    if (ii.hbmColor && GetObject(ii.hbmColor, sizeof(bm), &bm)) {
        w = bm.bmWidth;
        h = bm.bmHeight;
    } else if (ii.hbmMask && GetObject(ii.hbmMask, sizeof(bm), &bm)) {
        w = bm.bmWidth;
        h = bm.bmHeight / 2;
    }
    int hx = (int)ii.xHotspot, hy = (int)ii.yHotspot;
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (w <= 0 || h <= 0) return false;
    if (w > 128 || h > 128) {  // cabe num byte e não pesa na rede
        double k = 128.0 / std::max(w, h);
        hx = (int)(hx * k);
        hy = (int)(hy * k);
        w = std::max(1, (int)(w * k));
        h = std::max(1, (int)(h * k));
    }

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // de cima para baixo
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    uint8_t* px[2] = {};
    HBITMAP bmp[2] = {};
    bool ok = dc != nullptr;
    for (int i = 0; i < 2 && ok; i++) {
        bmp[i] = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void**)&px[i], nullptr, 0);
        if (!bmp[i]) { ok = false; break; }
        std::memset(px[i], i ? 0xFF : 0x00, (size_t)w * h * 4);
        HGDIOBJ old = SelectObject(dc, bmp[i]);
        DrawIconEx(dc, 0, 0, c, w, h, 0, nullptr, DI_NORMAL);
        GdiFlush();
        SelectObject(dc, old);
    }
    if (ok) {
        out.w = w; out.h = h; out.hx = std::min(hx, w - 1); out.hy = std::min(hy, h - 1);
        out.bgra.assign((size_t)w * h * 4, 0);
        std::vector<uint8_t> invert((size_t)w * h, 0);
        for (int i = 0; i < w * h; i++) {
            const uint8_t* b = px[0] + i * 4;
            const uint8_t* wh = px[1] + i * 4;
            uint8_t* o = out.bgra.data() + i * 4;
            int diff = ((wh[0] - b[0]) + (wh[1] - b[1]) + (wh[2] - b[2])) / 3;
            if (diff < -64) {  // inverte a cor do fundo
                invert[i] = 1;
                o[0] = o[1] = o[2] = 255;
                o[3] = 255;
                continue;
            }
            int a = std::clamp(255 - diff, 0, 255);
            if (a == 0) continue;
            for (int k = 0; k < 3; k++) o[k] = (uint8_t)std::min(255, b[k] * 255 / a);
            o[3] = (uint8_t)a;
        }
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                if (!invert[y * w + x]) continue;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int nx = x + dx, ny = y + dy;
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                        uint8_t* o = out.bgra.data() + (ny * w + nx) * 4;
                        if (!invert[ny * w + nx] && o[3] < 128) { o[0] = o[1] = o[2] = 0; o[3] = 255; }
                    }
            }
    }
    for (auto b : bmp) if (b) DeleteObject(b);
    if (dc) DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ok;
}

void CursorServer::sendShape(uint32_t id) {
    auto it = shapes_.find(id);
    if (it == shapes_.end()) return;
    const Shape& s = it->second;
    int size = (int)s.bgra.size();
    int total = (size + CURSOR_CHUNK - 1) / CURSOR_CHUNK;
    uint8_t msg[14 + CURSOR_CHUNK];
    for (int seq = 0; seq < total; seq++) {
        int off = seq * CURSOR_CHUNK;
        int n = std::min(CURSOR_CHUNK, size - off);
        msg[0] = MSG_CURSOR_SHAPE;
        msg[1] = 0;
        put32(msg + 2, id);
        msg[6] = (uint8_t)s.w;
        msg[7] = (uint8_t)s.h;
        msg[8] = (uint8_t)s.hx;
        msg[9] = (uint8_t)s.hy;
        put16(msg + 10, (uint16_t)seq);
        put16(msg + 12, (uint16_t)total);
        std::memcpy(msg + 14, s.bgra.data() + off, n);
        server_.sendLib(msg, 14 + n);
    }
}

}  // namespace bg
