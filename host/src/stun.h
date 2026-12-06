#pragma once
// STUN (RFC 5389), só o necessário: "servidor, de qual IP e porta você está me vendo?".
// Usado para descobrir o endereço público do PC na internet (inclusive atrás de CGNAT).
#include <cstdint>
#include <cstring>
#include <random>
#include <string>

namespace bg {

inline void stunBuildRequest(uint8_t req[20]) {
    static const uint8_t head[8] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
    std::memcpy(req, head, 8);
    std::random_device rd;
    for (int i = 8; i < 20; i++) req[i] = (uint8_t)rd();
}

// É uma resposta STUN de sucesso? (byte 0/1 = 0x0101 e o "magic cookie" no lugar certo)
inline bool stunIsResponse(const uint8_t* buf, int n) {
    return n >= 20 && buf[0] == 0x01 && buf[1] == 0x01 && buf[4] == 0x21 && buf[5] == 0x12 && buf[6] == 0xA4 &&
           buf[7] == 0x42;
}

// Lê o endereço mapeado (ip em texto, porta). [txid] = os 12 bytes do pedido, ou nullptr para não conferir.
inline bool stunParseResponse(const uint8_t* buf, int n, const uint8_t* txid, std::string& ip, int& port) {
    if (!stunIsResponse(buf, n)) return false;
    if (txid && std::memcmp(buf + 8, txid, 12) != 0) return false;
    int len = (buf[2] << 8) | buf[3];
    int p = 20, end = (20 + len < n) ? 20 + len : n;
    bool found = false;
    while (p + 4 <= end) {
        int type = (buf[p] << 8) | buf[p + 1];
        int alen = (buf[p + 2] << 8) | buf[p + 3];
        const uint8_t* v = buf + p + 4;
        if (p + 4 + alen > end) break;
        if ((type == 0x0020 || type == 0x0001) && alen >= 20 && v[1] == 0x02) {  // IPv6
            int pt = (v[2] << 8) | v[3];
            uint8_t a[16];
            for (int i = 0; i < 16; i++) a[i] = v[4 + i];
            if (type == 0x0020) {
                pt ^= 0x2112;
                for (int i = 0; i < 16; i++) a[i] ^= buf[4 + i];  // cookie (4) + id do pedido (12)
            }
            static const char* hx = "0123456789abcdef";
            ip.clear();
            for (int g = 0; g < 8; g++) {
                if (g) ip += ':';
                int w = (a[g * 2] << 8) | a[g * 2 + 1];
                bool started = false;
                for (int sh = 12; sh >= 0; sh -= 4) {
                    int d = (w >> sh) & 15;
                    if (d || started || sh == 0) { ip += hx[d]; started = true; }
                }
            }
            port = pt;
            found = true;
            if (type == 0x0020) return true;
        } else if ((type == 0x0020 || type == 0x0001) && alen >= 8 && v[1] == 0x01) {
            int pt = (v[2] << 8) | v[3];
            uint8_t a[4] = {v[4], v[5], v[6], v[7]};
            if (type == 0x0020) {  // XOR-MAPPED-ADDRESS
                pt ^= 0x2112;
                a[0] ^= 0x21; a[1] ^= 0x12; a[2] ^= 0xA4; a[3] ^= 0x42;
            }
            ip = std::to_string(a[0]) + "." + std::to_string(a[1]) + "." + std::to_string(a[2]) + "." +
                 std::to_string(a[3]);
            port = pt;
            found = true;
            if (type == 0x0020) return true;
        }
        p += 4 + ((alen + 3) & ~3);
    }
    return found;
}

}  // namespace bg
