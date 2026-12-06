#pragma once
// Rede UDP. Uma thread dedicada recebe as mensagens do celular e responde PING na hora
// (sem esperar a captura de tela), o que deixa o ping e a sincronização de relógio precisos.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <cstring>
#include <cstdlib>
#include "input.h"
#include "rate_control.h"
#include "crypto.h"
#include "protocol.h"
#include <map>
#include <memory>
#include <functional>

namespace bg {

// O socket do jogo é IPv6 com IPv4 junto (dual-stack): endereços IPv4 viram "::ffff:a.b.c.d".
inline sockaddr_in6 toV6(const sockaddr_in& a) {
    sockaddr_in6 r{};
    r.sin6_family = AF_INET6;
    r.sin6_port = a.sin_port;
    r.sin6_addr.s6_addr[10] = 0xFF;
    r.sin6_addr.s6_addr[11] = 0xFF;
    std::memcpy(&r.sin6_addr.s6_addr[12], &a.sin_addr, 4);
    return r;
}
// Se for um IPv4 (mapeado), devolve true e o endereço em ordem normal (host).
inline bool v4Of(const sockaddr_in6& a, uint32_t& out) {
    static const uint8_t pre[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    if (std::memcmp(a.sin6_addr.s6_addr, pre, 12) != 0) return false;
    const uint8_t* b = a.sin6_addr.s6_addr + 12;
    out = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    return true;
}
// "ip:porta" (IPv4) ou "[ip]:porta" (IPv6) -> endereço. false = texto inválido.
inline bool parseEndpoint(const std::string& ep, sockaddr_in6& out) {
    size_t colon = ep.rfind(':');
    if (colon == std::string::npos || colon == 0) return false;
    std::string host = ep.substr(0, colon);
    int port = atoi(ep.c_str() + colon + 1);
    if (port <= 0 || port > 65535) return false;
    if (host.size() > 2 && host.front() == '[' && host.back() == ']') {
        sockaddr_in6 r{};
        r.sin6_family = AF_INET6;
        if (inet_pton(AF_INET6, host.substr(1, host.size() - 2).c_str(), &r.sin6_addr) != 1) return false;
        r.sin6_port = htons((uint16_t)port);
        out = r;
        return true;
    }
    sockaddr_in v4{};
    v4.sin_family = AF_INET;
    if (inet_pton(AF_INET, host.c_str(), &v4.sin_addr) != 1) return false;
    v4.sin_port = htons((uint16_t)port);
    out = toV6(v4);
    return true;
}
// Rede de casa? IPv4 privado/local ou IPv6 local (fe80::/10, fc00::/7).
inline bool isLanAddr(const sockaddr_in6& a) {
    uint32_t v;
    if (v4Of(a, v))
        return (v >> 24) == 10 || (v >> 20) == 0xAC1 || (v >> 16) == 0xC0A8 || (v >> 24) == 127 || (v >> 16) == 0xA9FE;
    const uint8_t* b = a.sin6_addr.s6_addr;
    return (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) || (b[0] & 0xFE) == 0xFC;
}

// Chaves de cifra de uma sessão (uma por fluxo/thread) e os contadores (o nonce nunca se repete).
struct SessionCipher {
    AeadKey video, audio, pong, lib;
    std::atomic<uint64_t> videoCtr{0}, audioCtr{0}, pongCtr{0}, libCtr{0};
};

struct ClientEvents {
    bool keyframeRequested = false;
    bool newClient = false;
    bool codecPreferenceChanged = false;
    bool profileChanged = false;  // celular trocou de Wi-Fi (ex.: 5 GHz -> 2,4 GHz)
};

class UdpServer {
public:
    ~UdpServer();
    bool start(uint16_t port, InputInjector* input);
    void setIdentity(const std::string& id, const std::string& name) { hostId_ = id; hostName_ = name; }
    std::string clientName() const;
    // Chave de pareamento (do QR code). Celulares só controlam o PC depois de provar que têm a chave.
    void setPairKey(const std::string& hex) { havePairKey_ = fromHex(hex, pairKey_, KEY_SIZE); }
    void stop();
    // Retorna (e zera) os eventos acumulados pela thread de rede. Não bloqueia.
    ClientEvents poll();
    bool hasClient() const { return haveClient_; }
    // O celular conectado está fora da rede de casa (veio pela internet)?
    bool clientIsRemote() const { return clientRemote_; }
    bool clientSlowWifi() const { return clientSlowWifi_; }
    // Correção de erros: % de pacotes de paridade por quadro (0 = desligada).
    void setFecPercent(int p) { fecPercent_ = p; }
    void sendFrame(const std::vector<uint8_t>& frame, bool keyframe, bool hevc, uint32_t frameId, uint64_t captureTimeUs);
    bool clientWantsHevc() const { return clientWantsHevc_; }
    bool clientWantsAudio() const { return clientWantsAudio_; }
    // O celular está no modo mouse (quer ver o cursor do PC)?
    bool clientWantsCursor() const { return haveClient_ && clientWantsCursor_; }
    // Envia um pedaço de áudio PCM 16 bits estéreo (chamado pela thread de áudio).
    void sendAudio(const int16_t* pcm, int frames, int sampleRate, uint64_t captureUs);

    static std::vector<std::string> localAddresses();
    static std::string localMacs();
    // Endereço público desta porta na internet ("ip:porta", visto pelo STUN; vazio = ainda não sabe).
    std::string publicEndpoint() {
        std::lock_guard<std::mutex> lock(publicMutex_);
        return publicEp_;
    }
    // Endereço IPv6 público desta porta ("[ip]:porta"; vazio = sem IPv6 ou ainda não sabe).
    std::string publicEndpoint6() {
        std::lock_guard<std::mutex> lock(publicMutex_);
        return publicEp6_;
    }
    // Manda um pacote mínimo para [to]: abre o caminho no NAT/CGNAT para o celular conseguir entrar.
    void punch(const sockaddr_in6& to);

    // Biblioteca de jogos: pedidos do celular (já conferidos) vão para este callback (tipo, id do jogo).
    // É chamado na thread de rede: deve só enfileirar.
    std::function<void(uint8_t, std::string)> onLibrary;
    // Manda uma resposta da biblioteca (cifrada) para o celular conectado. Pode ser chamado de outra thread.
    void sendLib(const uint8_t* plain, int n);
    // Texto com os dados do PC para o resumo da sessão no celular (placa, processador, encoder...).
    void setHostInfo(const std::string& info) {
        std::lock_guard<std::mutex> lock(infoMutex_);
        hostInfo_ = info;
    }
    // Comandos de controle recebidos desde a última chamada (para as estatísticas).
    uint64_t takeInputCount() { return inputCount_.exchange(0); }
    // Último boletim de rede do celular ainda não lido (false = nenhum novo).
    bool takeReport(NetReport& out) {
        std::lock_guard<std::mutex> lock(reportMutex_);
        if (!haveReport_) return false;
        out = report_;
        haveReport_ = false;
        return true;
    }

private:
    void receiveLoop();
    void handleAuthRequest(const uint8_t* buf, int n, const sockaddr_in6& from, uint64_t now);
    void handleAuthProof(const uint8_t* buf, int n, const sockaddr_in6& from, uint64_t now);
    // Confere se a mensagem veio do celular autenticado, com assinatura válida e não repetida.
    bool verifySigned(const uint8_t* buf, int n, const sockaddr_in6& from, int minBody);
    static std::string addrName(const sockaddr_in6& a);
    std::string hostId_, hostName_;
    uint16_t port_ = 0;

    SOCKET sock_ = INVALID_SOCKET;   // IPv4
    SOCKET sock6_ = INVALID_SOCKET;  // IPv6 (mesma porta)
    SOCKET qosSock_ = INVALID_SOCKET;
    int sendTo(const void* data, int len, const sockaddr_in6& to);
    std::thread thread_;
    std::atomic<bool> running_{false};

    std::mutex clientMutex_;
    sockaddr_in6 client_{};
    std::atomic<bool> haveClient_{false};
    std::atomic<uint64_t> lastHelloUs_{0};
    std::atomic<bool> keyframeRequested_{false};
    std::atomic<bool> newClient_{false};

    std::vector<uint8_t> packet_;

    InputInjector* input_ = nullptr;
    bool haveInputSeq_ = false;
    bool haveMouseSeq_ = false;
    uint32_t lastMouseSeq_ = 0;
    bool haveKeyId_ = false;
    uint16_t lastKeyId_ = 0;
    std::atomic<bool> clientWantsCursor_{false};
    std::atomic<bool> clientSlowWifi_{false};
    std::atomic<int> fecPercent_{0};
    std::vector<uint8_t> parity_;  // só a thread do motor usa (sendFrame)
    std::atomic<bool> profileChanged_{false};
    uint32_t lastInputSeq_ = 0;
    std::atomic<uint64_t> inputCount_{0};
    uint32_t audioSeq_ = 0;
    std::string publicEp6_;
    // Áudio de reserva (redes com perda): cópia leve (mono, 16 kHz) dos 2 pedaços anteriores vai junto
    // com cada pedaço novo; se um se perder, o celular usa a cópia em vez de deixar um estalo.
    struct AudioCopy { uint32_t seq = 0; uint16_t n = 0; int16_t s[400]; };
    AudioCopy audioHist_[2];
    int audioHistCount_ = 0;
    // QoS (prioridade no roteador / Wi-Fi): fluxo de "áudio e vídeo" do Windows (qWAVE).
    void applyQos(const sockaddr_in6& dest);
    HANDLE qosHandle_ = nullptr;
    unsigned long qosFlow_ = 0;
    std::atomic<bool> clientWantsAudio_{true};
    std::atomic<bool> clientWantsHevc_{false};
    std::atomic<bool> codecChanged_{false};
    struct PendingAuth {
        uint8_t cn[bg::NONCE_SIZE], sn[bg::NONCE_SIZE];
        std::string deviceId, name;
        uint8_t mode = 0;
        uint64_t createdUs = 0;
    };
    std::map<std::string, PendingAuth> pending_;  // por ip:porta, só na thread de rede
    uint8_t pairKey_[KEY_SIZE] = {};
    bool havePairKey_ = false;
    uint8_t sessionKey_[KEY_SIZE] = {};
    uint32_t highestCounter_ = 0;
    uint64_t counterWindow_ = 0;
    std::string clientDevice_;
    std::shared_ptr<SessionCipher> cipher_;  // protegido por clientMutex_
    AeadKey keyCipher_;                      // decifra o teclado do celular (só a thread de rede usa)
    std::mutex libSendMutex_;
    std::mutex infoMutex_;
    std::string hostInfo_;
    std::atomic<bool> clientRemote_{false};
    std::vector<uint8_t> encFrame_;          // quadro de vídeo cifrado + etiqueta (só a thread do motor usa)
    // Cifra [plain] (n bytes, tipo no byte 0) para [out]. Devolve o tamanho final (n + SEAL_OVERHEAD).
    static int seal(AeadKey& key, std::atomic<uint64_t>& ctr, const char sid[4], const uint8_t* plain, int n,
                    uint8_t* out);
    std::mutex publicMutex_;
    std::string publicEp_;
    uint64_t lastStunUs_ = 0;
    std::mutex reportMutex_;
    NetReport report_;
    bool haveReport_ = false;
};

}  // namespace bg
