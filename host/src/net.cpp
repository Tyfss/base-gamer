#include "net.h"
#include <cwctype>
#include <qos2.h>
#include "log.h"
#include "clock.h"
#include "protocol.h"
#include "config.h"
#include "remote.h"
#include "stun.h"
#include <iphlpapi.h>
#include <cstdio>
#include <cstring>

namespace bg {

constexpr uint64_t CLIENT_TIMEOUT_US = 5000000;  // 5 s sem HELLO = celular desconectou

UdpServer::~UdpServer() {
    stop();
    if (qosHandle_) QOSCloseHandle(qosHandle_);
    WSACleanup();
}

bool UdpServer::start(uint16_t port, InputInjector* input) {
    input_ = input;
    port_ = port;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock_ == INVALID_SOCKET) return false;

    int sndbuf = 4 * 1024 * 1024;
    setsockopt(sock_, SOL_SOCKET, SO_SNDBUF, (const char*)&sndbuf, sizeof(sndbuf));
    int tos = 0xB8;  // QoS: tráfego interativo
    setsockopt(sock_, IPPROTO_IP, IP_TOS, (const char*)&tos, sizeof(tos));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(sock_, (sockaddr*)&addr, sizeof(addr)) != 0) {
        logf("[rede] Nao consegui usar a porta %u (outro programa usando?)\n", port);
        return false;
    }
    // Segundo socket, só IPv6, na mesma porta: pelo IPv6 não existe CGNAT (cada aparelho tem endereço próprio).
    sock6_ = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (sock6_ != INVALID_SOCKET) {
        DWORD v6only = 1;
        setsockopt(sock6_, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&v6only, sizeof(v6only));
        setsockopt(sock6_, SOL_SOCKET, SO_SNDBUF, (const char*)&sndbuf, sizeof(sndbuf));
        sockaddr_in6 a6{};
        a6.sin6_family = AF_INET6;
        a6.sin6_addr = in6addr_any;
        a6.sin6_port = htons(port);
        if (bind(sock6_, (sockaddr*)&a6, sizeof(a6)) != 0) {
            closesocket(sock6_);
            sock6_ = INVALID_SOCKET;
            logf("[rede] IPv6 indisponivel nesta porta (segue so com IPv4)\n");
        }
    }
    packet_.resize(FEC_HEADER_SIZE + MAX_PAYLOAD);
    running_ = true;
    thread_ = std::thread([this] { receiveLoop(); });
    return true;
}

void UdpServer::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    if (sock_ != INVALID_SOCKET) {
        closesocket(sock_);
        sock_ = INVALID_SOCKET;
    }
    if (sock6_ != INVALID_SOCKET) {
        closesocket(sock6_);
        sock6_ = INVALID_SOCKET;
    }
}

static std::string addrKey(const sockaddr_in6& a) {
    return std::string((const char*)a.sin6_addr.s6_addr, 16) + std::string((const char*)&a.sin6_port, 2);
}

static bool sameAddr(const sockaddr_in6& a, const sockaddr_in6& b) {
    return std::memcmp(a.sin6_addr.s6_addr, b.sin6_addr.s6_addr, 16) == 0 && a.sin6_port == b.sin6_port;
}

// Endereço IPv4 "normal" a partir do formato interno (IPv4 mapeado em IPv6).
static sockaddr_in toV4(const sockaddr_in6& a) {
    sockaddr_in r{};
    r.sin_family = AF_INET;
    r.sin_port = a.sin6_port;
    std::memcpy(&r.sin_addr, &a.sin6_addr.s6_addr[12], 4);
    return r;
}

int UdpServer::sendTo(const void* data, int len, const sockaddr_in6& to) {
    uint32_t v;
    if (v4Of(to, v)) {
        sockaddr_in a = toV4(to);
        return sendto(sock_, (const char*)data, len, 0, (const sockaddr*)&a, sizeof(a));
    }
    if (sock6_ == INVALID_SOCKET) return -1;
    return sendto(sock6_, (const char*)data, len, 0, (const sockaddr*)&to, sizeof(to));
}

void UdpServer::handleAuthRequest(const uint8_t* buf, int n, const sockaddr_in6& from, uint64_t now) {
    // type, ver, deviceId[16], clientNonce[16], mode, nameLen, name
    if (n < 36) return;
    if (buf[1] < PROTOCOL_VERSION) {  // app antigo (sem cifra): não responde
        static uint64_t lastWarn = 0;
        if (now - lastWarn > 10'000'000) {
            lastWarn = now;
            logf("[seguranca] Celular com app desatualizado (protocolo %u). Atualize o app no celular.\n", buf[1]);
        }
        return;
    }
    // Limpa pedidos velhos e limita a quantidade (proteção contra excesso de pedidos).
    for (auto it = pending_.begin(); it != pending_.end();)
        it = (now - it->second.createdUs > 10'000'000) ? pending_.erase(it) : std::next(it);
    if (pending_.size() > 32) pending_.clear();

    PendingAuth p;
    p.deviceId.assign((const char*)buf + 2, 16);
    std::memcpy(p.cn, buf + 18, NONCE_SIZE);
    p.mode = buf[34];
    int nameLen = buf[35];
    if (36 + nameLen <= n) p.name.assign((const char*)buf + 36, nameLen);
    randomBytes(p.sn, NONCE_SIZE);
    p.createdUs = now;
    pending_[addrKey(from)] = p;

    uint8_t r[1 + 2 * NONCE_SIZE];
    r[0] = MSG_AUTH_CHALLENGE;
    std::memcpy(r + 1, p.sn, NONCE_SIZE);
    std::memcpy(r + 1 + NONCE_SIZE, p.cn, NONCE_SIZE);
    sendTo(r, sizeof(r), from);
}

void UdpServer::handleAuthProof(const uint8_t* buf, int n, const sockaddr_in6& from, uint64_t now) {
    // type, mode, deviceId[16], prova[32]
    if (n < 50) return;
    auto it = pending_.find(addrKey(from));
    if (it == pending_.end()) return;
    PendingAuth p = it->second;
    pending_.erase(it);
    std::string deviceId((const char*)buf + 2, 16);
    uint8_t mode = buf[1];
    if (deviceId != p.deviceId || mode != p.mode) return;

    // Qual chave o celular deveria ter?
    uint8_t key[KEY_SIZE];
    bool haveKey = false;
    Device known;
    if (mode == 0) {
        haveKey = findDevice(deviceId, known) && fromHex(known.keyHex, key, KEY_SIZE);
    } else if (havePairKey_) {
        std::memcpy(key, pairKey_, KEY_SIZE);
        haveKey = true;
    }

    uint8_t expected[32];
    bool ok = false;
    if (haveKey) {
        hmacSha256(key, KEY_SIZE, {bytesOf("BG-AUTH"), {p.cn, NONCE_SIZE}, {p.sn, NONCE_SIZE},
                                   {(const uint8_t*)deviceId.data(), 16}}, expected);
        ok = constantTimeEqual(expected, buf + 18, 32);
    }

    uint8_t r[2 + 32 + 32] = {};
    r[0] = MSG_AUTH_RESULT;
    r[1] = ok ? 0 : 1;
    int rlen = 2;
    if (!ok) {
        logf("[seguranca] Conexao RECUSADA de %s (%s): %s\n", addrName(from).c_str(),
             p.name.empty() ? "?" : p.name.c_str(),
             mode == 0 ? "celular nao autorizado (removido ou PC reconfigurado)" : "QR code antigo ou invalido");
        sendTo(r, rlen, from);
        return;
    }

    // Prova de que o PC também conhece a chave (o celular confere: não é um PC falso).
    hmacSha256(key, KEY_SIZE, {bytesOf("BG-OK"), {p.cn, NONCE_SIZE}, {p.sn, NONCE_SIZE}}, r + 2);
    rlen = 34;
    uint8_t usedKey[KEY_SIZE];
    std::memcpy(usedKey, key, KEY_SIZE);

    if (mode == 1) {
        // Primeiro pareamento: gera a chave própria deste celular e entrega cifrada.
        uint8_t kdev[KEY_SIZE], pad[32];
        randomBytes(kdev, KEY_SIZE);
        hmacSha256(pairKey_, KEY_SIZE, {bytesOf("BG-KDEV"), {p.cn, NONCE_SIZE}, {p.sn, NONCE_SIZE}}, pad);
        for (int i = 0; i < 32; i++) r[34 + i] = kdev[i] ^ pad[i];
        rlen = 66;
        Device d;
        d.id = deviceId;
        d.name = p.name.empty() ? "Celular" : p.name;
        d.keyHex = toHex(kdev, KEY_SIZE);
        saveDevice(d);
        logf("[seguranca] Novo celular autorizado: %s\n", d.name.c_str());
    }
    sendTo(r, rlen, from);

    // Sessão nova: este passa a ser o celular conectado.
    std::lock_guard<std::mutex> lock(clientMutex_);
    hmacSha256(usedKey, KEY_SIZE, {bytesOf("BG-SESSION"), {p.cn, NONCE_SIZE}, {p.sn, NONCE_SIZE}}, sessionKey_);
    {
        uint8_t encKey[32];
        hmacSha256(sessionKey_, KEY_SIZE, {bytesOf("BG-ENC-PC")}, encKey);
        auto c = std::make_shared<SessionCipher>();
        c->video.init(encKey);
        c->audio.init(encKey);
        c->pong.init(encKey);
        c->lib.init(encKey);
        cipher_ = c;
        uint8_t inKey[32];
        hmacSha256(sessionKey_, KEY_SIZE, {bytesOf("BG-ENC-PH")}, inKey);
        keyCipher_.init(inKey);
    }
    {
        // Rede de casa = endereço privado (192.168.x, 10.x, 172.16-31.x). O resto veio pela internet.
        clientRemote_ = !isLanAddr(from);
    }
    highestCounter_ = 0;
    counterWindow_ = 0;
    haveInputSeq_ = false;
    haveMouseSeq_ = false;
    haveKeyId_ = false;
    clientWantsCursor_ = false;
    clientSlowWifi_ = false;
    if (input_) input_->reset();
    client_ = from;
    applyQos(from);
    audioHistCount_ = 0;
    clientDevice_ = p.name;
    haveClient_ = true;
    newClient_ = true;
    keyframeRequested_ = true;
    lastHelloUs_ = now;
    logf("[rede] Celular conectado: %s (%s)\n", p.name.c_str(), addrName(from).c_str());
}

bool UdpServer::verifySigned(const uint8_t* buf, int n, const sockaddr_in6& from, int minBody) {
    if (n < minBody + MAC_TRAILER_SIZE) return false;
    int body = n - MAC_TRAILER_SIZE;
    std::lock_guard<std::mutex> lock(clientMutex_);
    if (!haveClient_ || !sameAddr(from, client_)) return false;
    uint32_t counter = get32(buf + body);
    uint8_t mac[32];
    hmacSha256(sessionKey_, KEY_SIZE, {{buf, (size_t)body}, {buf + body, 4}}, mac);
    if (!constantTimeEqual(mac, buf + body + 4, 12)) return false;
    // Anti-repetição: aceita cada contador uma vez só (janela de 64, a ordem pode variar um pouco).
    if (counter > highestCounter_) {
        uint32_t shift = counter - highestCounter_;
        counterWindow_ = shift >= 64 ? 0 : counterWindow_ << shift;
        counterWindow_ |= 1;
        highestCounter_ = counter;
        return true;
    }
    uint32_t diff = highestCounter_ - counter;
    if (diff >= 64) return false;
    uint64_t bit = 1ULL << diff;
    if (counterWindow_ & bit) return false;
    counterWindow_ |= bit;
    return true;
}

void UdpServer::receiveLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    uint8_t buf[256];
    while (running_) {
        sockaddr_in6 from{};
        int n = -1;
        {
            WSAPOLLFD fds[2] = {};
            fds[0].fd = sock_;
            fds[0].events = POLLRDNORM;
            int nf = 1;
            if (sock6_ != INVALID_SOCKET) {
                fds[1].fd = sock6_;
                fds[1].events = POLLRDNORM;
                nf = 2;
            }
            if (WSAPoll(fds, nf, 100) > 0) {
                if (fds[0].revents & (POLLRDNORM | POLLERR | POLLHUP)) {
                    sockaddr_in f4{};
                    int fl = sizeof(f4);
                    n = recvfrom(sock_, (char*)buf, sizeof(buf), 0, (sockaddr*)&f4, &fl);
                    from = toV6(f4);
                } else if (nf == 2 && (fds[1].revents & (POLLRDNORM | POLLERR | POLLHUP))) {
                    int fl = sizeof(from);
                    n = recvfrom(sock6_, (char*)buf, sizeof(buf), 0, (sockaddr*)&from, &fl);
                }
            }
        }
        uint64_t now = nowUs();

        // A cada 20 s pergunta ao STUN de onde a internet vê esta porta. Isso também mantém
        // o caminho aberto no roteador/CGNAT (senão ele "esquece" a porta depois de ~30 s parada).
        if (now - lastStunUs_ > 20'000'000) {
            sockaddr_in st;
            uint8_t req[20];
            stunBuildRequest(req);
            if (stunServerAddr(st)) {
                sockaddr_in6 st6 = toV6(st);
                sendTo(req, sizeof(req), st6);
                lastStunUs_ = now;
            }
            sockaddr_in6 s6;
            if (stunServerAddr6(s6)) sendTo(req, sizeof(req), s6);
        }

        if (n > 0 && stunIsResponse(buf, n)) {
            sockaddr_in st;
            sockaddr_in6 s6;
            std::string ip;
            int p = 0;
            bool fromV4 = stunServerAddr(st) && sameAddr(from, toV6(st));
            bool fromV6 = stunServerAddr6(s6) && sameAddr(from, s6);
            if ((fromV4 || fromV6) && stunParseResponse(buf, n, nullptr, ip, p)) {
                bool isV6 = ip.find(':') != std::string::npos;
                std::string ep = isV6 ? "[" + ip + "]:" + std::to_string(p) : ip + ":" + std::to_string(p);
                std::lock_guard<std::mutex> lock(publicMutex_);
                std::string& cur = isV6 ? publicEp6_ : publicEp_;
                if (ep != cur) {
                    cur = ep;
                    logf("[fora de casa] Endereco desta porta na internet: %s\n", ep.c_str());
                }
            }
            continue;
        }

        if (n > 0) {
            uint8_t type = buf[0];
            if (type == MSG_DISCOVER) {
                // Alguém na rede procurando PCs: responde com id e nome (isso não dá acesso a nada).
                // Só para a rede de casa: pela internet ninguém precisa (nem deve) descobrir o nome do PC.
                if (!isLanAddr(from)) continue;
                uint8_t r[128] = {};
                r[0] = MSG_DISCOVER_REPLY;
                r[1] = PROTOCOL_VERSION;
                put16(r + 2, port_);
                std::memcpy(r + 4, hostId_.data(), hostId_.size() < 16 ? hostId_.size() : 16);
                size_t nl = hostName_.size() < 64 ? hostName_.size() : 64;
                r[20] = (uint8_t)nl;
                std::memcpy(r + 21, hostName_.data(), nl);
                // Depois do nome: endereço para fora de casa ("ip:porta"), para o celular manter atualizado.
                std::string pub = remotePublicAddr();
                size_t pl = pub.size() < 32 ? pub.size() : 0;
                r[21 + nl] = (uint8_t)pl;
                std::memcpy(r + 22 + nl, pub.data(), pl);
                sendTo(r, (int)(22 + nl + pl), from);
            } else if (type == MSG_AUTH_REQUEST) {
                handleAuthRequest(buf, n, from, now);
            } else if (type == MSG_AUTH_PROOF) {
                handleAuthProof(buf, n, from, now);
            } else if (type == MSG_PING) {
                if (!verifySigned(buf, n, from, 16)) continue;
                // Responde imediatamente: é isso que deixa o ping preciso.
                uint8_t pong[24] = {};
                pong[0] = MSG_PONG;
                std::memcpy(pong + 8, buf + 8, 8);
                put64(pong + 16, nowUs());
                std::shared_ptr<SessionCipher> c;
                {
                    std::lock_guard<std::mutex> lock(clientMutex_);
                    c = cipher_;
                }
                if (!c) continue;
                uint8_t out[24 + SEAL_OVERHEAD];
                int len = seal(c->pong, c->pongCtr, "PON", pong, sizeof(pong), out);
                if (len > 0) sendTo(out, len, from);
            } else if (type == MSG_INPUT) {
                if (!verifySigned(buf, n, from, INPUT_MESSAGE_SIZE)) continue;
                // Comandos do controle: aplicados aqui mesmo, na hora em que chegam (menor atraso possível).
                uint32_t seq = get32(buf + 4);
                if (!haveInputSeq_ || (int32_t)(seq - lastInputSeq_) > 0) {
                    haveInputSeq_ = true;
                    lastInputSeq_ = seq;
                    GamepadState st;
                    st.buttons = get16(buf + 2);
                    st.leftTrigger = buf[8];
                    st.rightTrigger = buf[9];
                    st.lx = (int16_t)get16(buf + 12);
                    st.ly = (int16_t)get16(buf + 14);
                    st.rx = (int16_t)get16(buf + 16);
                    st.ry = (int16_t)get16(buf + 18);
                    if (input_) input_->apply(st);
                    inputCount_++;
                }
            } else if (type == MSG_MOUSE) {
                if (!verifySigned(buf, n, from, MOUSE_MESSAGE_SIZE)) continue;
                uint32_t seq = get32(buf + 4);
                if (haveMouseSeq_ && (int32_t)(seq - lastMouseSeq_) <= 0) continue;  // atrasado: já passou
                haveMouseSeq_ = true;
                lastMouseSeq_ = seq;
                if (input_)
                    input_->mouse(buf[1], (int16_t)get16(buf + 8), (int16_t)get16(buf + 10), (int16_t)get16(buf + 12),
                                  (int16_t)get16(buf + 14), (buf[2] & 1) != 0, get16(buf + 16), get16(buf + 18));
                inputCount_++;
            } else if (type == MSG_KEYBOARD) {
                // [tipo][n][nonce 8][eventos cifrados 5n]: o que se digita (ex.: senhas) não passa em claro na rede.
                if (!verifySigned(buf, n, from, 10)) continue;
                int body = n - MAC_TRAILER_SIZE;
                int count = buf[1];
                if (count > 16 || 10 + count * 5 != body) continue;
                uint8_t nonce[12] = {'K', 'B', 'D', 0};
                std::memcpy(nonce + 4, buf + 2, 8);
                uint8_t ev[16 * 5];
                if (!keyCipher_.xorStream(nonce, buf + 10, (size_t)count * 5, ev, true)) continue;
                // Os eventos vêm em ordem; aplica só os que ainda não foram aplicados (o celular reenvia).
                for (int i = 0; i < count; i++) {
                    const uint8_t* e = ev + i * 5;
                    uint16_t id = get16(e);
                    if (haveKeyId_ && (int16_t)(id - lastKeyId_) <= 0) continue;
                    haveKeyId_ = true;
                    lastKeyId_ = id;
                    if (input_) input_->key(e[2], get16(e + 3));
                }
                inputCount_++;
            } else if (type == MSG_HOST_INFO_REQUEST) {
                if (!verifySigned(buf, n, from, 2)) continue;
                std::string info;
                {
                    std::lock_guard<std::mutex> lock(infoMutex_);
                    info = hostInfo_;
                }
                std::vector<uint8_t> m(1 + std::min<size_t>(info.size(), 1000));
                m[0] = MSG_HOST_INFO;
                std::memcpy(m.data() + 1, info.data(), m.size() - 1);
                sendLib(m.data(), (int)m.size());
            } else if (type == MSG_HELLO) {
                if (!verifySigned(buf, n, from, 16)) continue;
                lastHelloUs_ = now;
                bool wantsHevc = (buf[1] & HELLO_FLAG_HEVC) != 0;
                if (wantsHevc != clientWantsHevc_.load()) {
                    clientWantsHevc_ = wantsHevc;
                    codecChanged_ = true;
                }
                clientWantsCursor_ = (buf[1] & HELLO_FLAG_CURSOR) != 0;
                bool slow = (buf[1] & HELLO_FLAG_SLOW_WIFI) != 0;
                if (slow != clientSlowWifi_.load()) {
                    clientSlowWifi_ = slow;
                    profileChanged_ = true;
                }
                bool wantsAudio = (buf[1] & HELLO_FLAG_AUDIO) != 0;
                if (wantsAudio != clientWantsAudio_.load()) {
                    clientWantsAudio_ = wantsAudio;
                    logf("[audio] Som no celular: %s\n", wantsAudio ? "LIGADO" : "DESLIGADO");
                }
            } else if (type == MSG_REPORT) {
                if (!verifySigned(buf, n, from, REPORT_MESSAGE_SIZE)) continue;
                NetReport r;
                r.framesLost = get16(buf + 2);
                r.framesReceived = (int)get32(buf + 4);
                r.avgNetMs = get32(buf + 8) / 1000.0;
                r.minNetMs = get32(buf + 12) / 1000.0;
                r.maxNetMs = get32(buf + 16) / 1000.0;
                std::lock_guard<std::mutex> lock(reportMutex_);
                if (haveReport_) {  // junta com o anterior que ainda não foi lido
                    r.framesLost += report_.framesLost;
                    r.framesReceived += report_.framesReceived;
                }
                report_ = r;
                haveReport_ = true;
            } else if (type == MSG_KEYFRAME_REQUEST) {
                if (!verifySigned(buf, n, from, 16)) continue;
                keyframeRequested_ = true;
            } else if (type == MSG_LIB_REQUEST || type == MSG_COVER_REQUEST || type == MSG_LAUNCH ||
                       type == MSG_CLOSE_GAME || type == MSG_FOCUS_GAME || type == MSG_KEYS || type == MSG_POWER ||
                       type == MSG_CURSOR_SHAPE_REQUEST) {
                if (!verifySigned(buf, n, from, 2)) continue;
                int body = n - MAC_TRAILER_SIZE;
                std::string id;
                if (type != MSG_LIB_REQUEST) {
                    int len = buf[1];
                    if (2 + len > body) continue;
                    id.assign((const char*)buf + 2, len);
                }
                if (onLibrary) onLibrary(type, id);
            }
        }

        if (haveClient_ && now - lastHelloUs_ > CLIENT_TIMEOUT_US) {
            std::lock_guard<std::mutex> lock(clientMutex_);
            logf("[rede] Celular desconectou (%s)\n", addrName(client_).c_str());
            haveClient_ = false;
            if (input_) input_->reset();  // solta todos os botões
        }
    }
}

void UdpServer::punch(const sockaddr_in6& to) {
    uint8_t b = MSG_PUNCH;
    sendTo(&b, 1, to);
}

void UdpServer::sendLib(const uint8_t* plain, int n) {
    if (!haveClient_ || n <= 0 || n > 1400) return;
    sockaddr_in6 dest;
    std::shared_ptr<SessionCipher> c;
    {
        std::lock_guard<std::mutex> lock(clientMutex_);
        dest = client_;
        c = cipher_;
    }
    if (!c) return;
    std::lock_guard<std::mutex> lock(libSendMutex_);  // a chave "lib" é usada por uma thread de cada vez
    uint8_t out[1400 + SEAL_OVERHEAD];
    int len = seal(c->lib, c->libCtr, "LIB", plain, n, out);
    if (len > 0) sendTo(out, len, dest);
}

ClientEvents UdpServer::poll() {
    ClientEvents ev;
    ev.keyframeRequested = keyframeRequested_.exchange(false);
    ev.newClient = newClient_.exchange(false);
    ev.codecPreferenceChanged = codecChanged_.exchange(false);
    ev.profileChanged = profileChanged_.exchange(false);
    return ev;
}

std::string UdpServer::clientName() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(clientMutex_));
    return (clientDevice_.empty() ? "" : clientDevice_ + " - ") + addrName(client_);
}

std::string UdpServer::addrName(const sockaddr_in6& a) {
    uint32_t v;
    if (v4Of(a, v))
        return std::to_string(v >> 24) + "." + std::to_string((v >> 16) & 255) + "." + std::to_string((v >> 8) & 255) +
               "." + std::to_string(v & 255) + ":" + std::to_string(ntohs(a.sin6_port));
    char ip[INET6_ADDRSTRLEN] = {};
    inet_ntop(AF_INET6, &a.sin6_addr, ip, sizeof(ip));
    return "[" + std::string(ip) + "]:" + std::to_string(ntohs(a.sin6_port));
}

int UdpServer::seal(AeadKey& key, std::atomic<uint64_t>& ctr, const char sid[4], const uint8_t* plain, int n,
                    uint8_t* out) {
    uint64_t c = ++ctr;
    uint8_t nonce[12];
    std::memcpy(nonce, sid, 4);
    put64(nonce + 4, c);
    out[0] = plain[0];
    put64(out + 1, c);
    if (!key.seal(nonce, out, 9, plain + 1, (size_t)(n - 1), out + 9, out + 9 + (n - 1))) return 0;
    return n + SEAL_OVERHEAD;
}

void UdpServer::sendFrame(const std::vector<uint8_t>& frame, bool keyframe, bool hevc, uint32_t frameId, uint64_t captureTimeUs) {
    if (!haveClient_ || frame.empty()) return;
    sockaddr_in6 dest;
    std::shared_ptr<SessionCipher> cipher;
    {
        std::lock_guard<std::mutex> lock(clientMutex_);
        dest = client_;
        cipher = cipher_;
    }
    if (!cipher) return;

    // Cifra o QUADRO inteiro de uma vez (não pacote por pacote): o celular decifra e confere
    // uma vez por quadro, o que custa bem menos do que fazer isso em cada um dos ~25-300 pacotes.
    // Etiqueta (16 bytes) vai no fim do quadro e cobre: id do quadro | flags | horário da captura | dados.
    uint8_t flags = (keyframe ? FLAG_KEYFRAME : 0) | (hevc ? FLAG_HEVC : 0);
    encFrame_.resize(frame.size() + 16);
    {
        uint8_t nonce[12] = {'V', 'F', 'R', 0};
        put32(nonce + 4, frameId);
        uint8_t aad[13];
        put32(aad, frameId);
        aad[4] = flags;
        put64(aad + 5, captureTimeUs);
        if (!cipher->video.seal(nonce, aad, sizeof(aad), frame.data(), frame.size(), encFrame_.data(),
                                encFrame_.data() + frame.size(), true))
            return;
    }
    const std::vector<uint8_t>& data = encFrame_;
    size_t count = (encFrame_.size() + MAX_PAYLOAD - 1) / MAX_PAYLOAD;
    if (count > 0xFFFF) return;
    uint64_t sendTime = nowUs();
    uint8_t* p = packet_.data();

    // "Pacing": os primeiros pacotes saem de uma vez (quadro normal = zero atraso extra).
    // Quadros grandes (keyframes, troca de cena) seguem num ritmo que o Wi-Fi aguenta,
    // em vez de despejar centenas de pacotes de uma vez e o roteador descartar alguns.
    // Wi-Fi 2,4 GHz: rajada menor e ritmo bem mais lento — senão o roteador descarta pedaços dos quadros
    // grandes e o celular fica pedindo keyframe (cada pedido = uma travadinha).
    bool slow = clientSlowWifi_;
    const size_t BURST_PACKETS = slow ? 12 : 40;           // ~14 KB / ~48 KB sem espera
    const double PACE_BYTES_PER_US = slow ? 7.5 : 30.0;    // ~60 Mbps / ~240 Mbps depois da rajada
    LARGE_INTEGER freq, start, cur;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    size_t pacedBytes = 0;

    for (size_t i = 0; i < count; i++) {
        if (i >= BURST_PACKETS) {
            double targetUs = pacedBytes / PACE_BYTES_PER_US;
            for (;;) {
                QueryPerformanceCounter(&cur);
                double elapsedUs = (cur.QuadPart - start.QuadPart) * 1e6 / (double)freq.QuadPart;
                if (elapsedUs >= targetUs) break;
                YieldProcessor();
            }
        }
        size_t offset = i * MAX_PAYLOAD;
        size_t size = data.size() - offset < (size_t)MAX_PAYLOAD ? data.size() - offset : (size_t)MAX_PAYLOAD;
        p[0] = MSG_VIDEO;
        p[1] = flags;
        put16(p + 2, (uint16_t)i);
        put16(p + 4, (uint16_t)count);
        put16(p + 6, (uint16_t)size);
        put32(p + 8, frameId);
        put64(p + 12, captureTimeUs);
        put64(p + 20, sendTime);
        std::memcpy(p + VIDEO_HEADER_SIZE, data.data() + offset, size);
        sendTo(p, (int)(VIDEO_HEADER_SIZE + size), dest);
        if (i >= BURST_PACKETS) pacedBytes += VIDEO_HEADER_SIZE + size;
        else if (i == BURST_PACKETS - 1) QueryPerformanceCounter(&start);  // o ritmo começa depois da rajada
    }

    // Correção de erros: m pacotes de paridade (XOR intercalado), no mesmo ritmo dos dados.
    int pct = fecPercent_;
    if (pct <= 0) return;
    size_t m = (count * (size_t)pct + 99) / 100;
    if (m < 1) m = 1;
    if (m > count) m = count;
    parity_.assign(m * MAX_PAYLOAD, 0);
    for (size_t i = 0; i < count; i++) {
        size_t offset = i * MAX_PAYLOAD;
        size_t size = std::min<size_t>(MAX_PAYLOAD, data.size() - offset);
        uint8_t* par = parity_.data() + (i % m) * MAX_PAYLOAD;
        const uint8_t* src = data.data() + offset;
        size_t w = 0;
        for (; w + 8 <= size; w += 8) {
            uint64_t a, b;
            std::memcpy(&a, par + w, 8);
            std::memcpy(&b, src + w, 8);
            a ^= b;
            std::memcpy(par + w, &a, 8);
        }
        for (; w < size; w++) par[w] ^= src[w];
    }
    size_t sentPaced = count;  // pacotes já enviados (para continuar o ritmo)
    for (size_t j = 0; j < m; j++, sentPaced++) {
        if (sentPaced >= BURST_PACKETS) {
            if (sentPaced == BURST_PACKETS) QueryPerformanceCounter(&start);
            double targetUs = pacedBytes / PACE_BYTES_PER_US;
            for (;;) {
                QueryPerformanceCounter(&cur);
                double elapsedUs = (cur.QuadPart - start.QuadPart) * 1e6 / (double)freq.QuadPart;
                if (elapsedUs >= targetUs) break;
                YieldProcessor();
            }
        }
        p[0] = MSG_VIDEO_FEC;
        p[1] = flags;
        put16(p + 2, (uint16_t)j);
        put16(p + 4, (uint16_t)count);
        put16(p + 6, (uint16_t)m);
        put32(p + 8, frameId);
        put64(p + 12, captureTimeUs);
        put64(p + 20, sendTime);
        put32(p + 28, (uint32_t)data.size());
        std::memcpy(p + FEC_HEADER_SIZE, parity_.data() + j * MAX_PAYLOAD, MAX_PAYLOAD);
        sendTo(p, FEC_HEADER_SIZE + MAX_PAYLOAD, dest);
        if (sentPaced >= BURST_PACKETS) pacedBytes += FEC_HEADER_SIZE + MAX_PAYLOAD;
    }
}

void UdpServer::applyQos(const sockaddr_in6& dest) {
    // Marca os pacotes como "áudio e vídeo": roteadores com WMM (quase todos) passam eles na frente do resto
    // no Wi-Fi. Sem permissão de administrador o Windows aceita esse tipo; se falhar, segue sem.
    if (!qosHandle_) {
        QOS_VERSION v{1, 0};
        if (!QOSCreateHandle(&v, &qosHandle_)) {
            qosHandle_ = nullptr;
            logf("[rede] Prioridade de rede (QoS) indisponivel (%lu)\n", GetLastError());
            return;
        }
    }
    if (qosFlow_) {
        QOSRemoveSocketFromFlow(qosHandle_, qosSock_, (QOS_FLOWID)qosFlow_, 0);
        qosFlow_ = 0;
    }
    QOS_FLOWID id = 0;
    uint32_t v;
    BOOL ok;
    if (v4Of(dest, v)) {
        sockaddr_in d = toV4(dest);
        qosSock_ = sock_;
        ok = QOSAddSocketToFlow(qosHandle_, sock_, (sockaddr*)&d, QOSTrafficTypeAudioVideo, QOS_NON_ADAPTIVE_FLOW, &id);
    } else {
        sockaddr_in6 d = dest;
        qosSock_ = sock6_;
        ok = QOSAddSocketToFlow(qosHandle_, sock6_, (sockaddr*)&d, QOSTrafficTypeAudioVideo, QOS_NON_ADAPTIVE_FLOW, &id);
    }
    if (ok) {
        qosFlow_ = id;
        logf("[rede] Prioridade de rede ligada (pacotes marcados como audio/video)\n");
    } else {
        logf("[rede] Prioridade de rede nao ligada (%lu)\n", GetLastError());
    }
}

void UdpServer::sendAudio(const int16_t* pcm, int frames, int sampleRate, uint64_t captureUs) {
    if (!haveClient_ || !clientWantsAudio_ || frames <= 0) return;
    sockaddr_in6 dest;
    std::shared_ptr<SessionCipher> cipher;
    {
        std::lock_guard<std::mutex> lock(clientMutex_);
        dest = client_;
        cipher = cipher_;
    }
    if (!cipher) return;
    uint8_t p[1600];
    size_t bytes = (size_t)frames * 4;
    if (bytes > (size_t)MAX_PAYLOAD) return;
    uint32_t seq = audioSeq_++;
    p[0] = MSG_AUDIO;
    p[1] = 2;
    put16(p + 2, (uint16_t)frames);
    put32(p + 4, (uint32_t)sampleRate);
    put32(p + 8, seq);
    put64(p + 12, captureUs);
    std::memcpy(p + AUDIO_HEADER_SIZE, pcm, bytes);  // Windows é little-endian, igual ao protocolo
    size_t n = AUDIO_HEADER_SIZE + bytes;

    // Redes com perda (fora de casa / Wi-Fi 2,4 GHz): junta as cópias leves dos 2 pedaços anteriores.
    //   [r u8] e r vezes: [seq u32][amostras u16][amostras int16, mono 16 kHz]
    int step = sampleRate % 16000 == 0 ? sampleRate / 16000 : 0;
    if (step > 0 && frames / step <= 400) {
        if (fecPercent_ > 0 && audioHistCount_ > 0) {
            p[n++] = (uint8_t)audioHistCount_;
            for (int i = 0; i < audioHistCount_; i++) {
                const AudioCopy& c = audioHist_[i];
                put32(p + n, c.seq);
                put16(p + n + 4, c.n);
                std::memcpy(p + n + 6, c.s, (size_t)c.n * 2);
                n += 6 + (size_t)c.n * 2;
            }
        }
        // Guarda a cópia leve deste pedaço (mais novo primeiro).
        audioHist_[1] = audioHist_[0];
        AudioCopy& c = audioHist_[0];
        c.seq = seq;
        c.n = (uint16_t)(frames / step);
        for (int i = 0; i < c.n; i++) {
            int sum = 0;
            for (int k = 0; k < step; k++) sum += pcm[(i * step + k) * 2] + pcm[(i * step + k) * 2 + 1];
            c.s[i] = (int16_t)(sum / (2 * step));
        }
        if (audioHistCount_ < 2) audioHistCount_++;
    }
    uint8_t out[1600 + SEAL_OVERHEAD];
    int len = seal(cipher->audio, cipher->audioCtr, "AUD", p, (int)n, out);
    if (len > 0) sendTo(out, len, dest);
}

std::vector<std::string> UdpServer::localAddresses() {
    std::vector<std::string> result;
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buf(size);
    auto* addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG r = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
        r = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size);
    }
    if (r != NO_ERROR) return result;
    for (auto* a = addrs; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            char ip[INET_ADDRSTRLEN] = {};
            auto* sin = (sockaddr_in*)u->Address.lpSockaddr;
            inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
            std::string name;
            for (const wchar_t* w = a->FriendlyName; w && *w; w++) name += (*w < 128) ? (char)*w : '?';
            std::string ipStr(ip);
            std::string hint;
            if (ipStr.rfind("192.168.56.", 0) == 0) hint = "  <- VirtualBox, NAO use";
            else if (ipStr.rfind("100.", 0) == 0) hint = "  <- Tailscale (fora de casa, fase futura)";
            result.push_back(ipStr + "  (" + name + ")" + hint);
        }
    }
    return result;
}

std::string UdpServer::localMacs() {
    // Endereços físicos das placas de rede (para o celular "acordar" o PC com Wake-on-LAN). Cabo primeiro.
    std::vector<std::string> wired, wifi;
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buf(size);
    auto* addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_UNICAST;
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, addrs, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
        r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, addrs, &size);
    }
    if (r != NO_ERROR) return "";
    for (auto* a = addrs; a; a = a->Next) {
        if (a->PhysicalAddressLength != 6) continue;
        if (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211) continue;
        std::wstring d = a->Description ? a->Description : L"";
        for (auto& c : d) c = (wchar_t)towlower(c);
        static const wchar_t* virt[] = {L"virtual", L"vpn", L"radmin", L"hyper-v", L"vmware", L"tap-", L"tunnel",
                                        L"bluetooth", L"loopback", L"wan miniport", L"zerotier", L"tailscale"};
        bool skip = false;
        for (auto* v : virt) if (d.find(v) != std::wstring::npos) skip = true;
        if (skip) continue;
        char mac[18];
        const uint8_t* m = a->PhysicalAddress;
        snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
        (a->IfType == IF_TYPE_ETHERNET_CSMACD ? wired : wifi).push_back(mac);
    }
    std::string out;
    for (auto& v : {wired, wifi})
        for (auto& mac : v) out += (out.empty() ? "" : ",") + mac;
    return out;
}

}  // namespace bg
