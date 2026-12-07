#include "remote.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>
#include <map>
#include <winhttp.h>
#include <ctime>
#include <set>
#include "config.h"
#include "crypto.h"
#include "log.h"
#include "net.h"
#include "stun.h"

namespace bg {

namespace {

std::mutex g_mutex;
RemoteInfo g_info;
std::atomic<unsigned> g_version{0};
std::thread g_thread;
std::atomic<bool> g_running{false};
std::atomic<bool> g_retest{false};
std::condition_variable g_cv;
std::mutex g_cvMutex;
uint16_t g_port = 0;

// Servidor STUN resolvido (usado também pelo servidor UDP do motor).
std::mutex g_stunMutex;
sockaddr_in g_stunAddr{};
bool g_haveStunAddr = false;
sockaddr_in6 g_stunAddr6{};
bool g_haveStunAddr6 = false;

// Servidor UDP ativo (do motor) e o ponto de encontro.
std::mutex g_srvMutex;
UdpServer* g_srv = nullptr;
std::thread g_rdvThread;
std::mutex g_rdvReqMutex;
HINTERNET g_rdvReq = nullptr;  // pedido em andamento (para cancelar ao sair)

// UPnP: o que precisamos lembrar para renovar/fechar a porta.
struct Gateway {
    bool ok = false;
    std::string host;
    int port = 80;
    std::string controlPath;
    std::string serviceType;
    std::string localIp;  // IP deste PC visto pelo roteador
};
Gateway g_gw;
Gateway g_fw6;                                 // firewall IPv6 do roteador (UPnP), se ele tiver
std::vector<std::string> g_upnpLocations;      // aparelhos UPnP achados no último teste
std::map<std::string, std::string> g_pinholes; // IPv6 do PC -> id do "buraquinho" no roteador

void publish(const RemoteInfo& info) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_info = info;
    g_version++;
}

// ---------------------------------------------------------------------------
// Utilidades
// ---------------------------------------------------------------------------
std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

bool resolve4(const char* host, uint16_t port, sockaddr_in& out) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, nullptr, &hints, &res) != 0 || !res) return false;
    out = *(sockaddr_in*)res->ai_addr;
    out.sin_port = htons(port);
    freeaddrinfo(res);
    return true;
}

std::string ipStr(const in_addr& a) {
    char b[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, b, sizeof(b));
    return b;
}

// Endereços que não existem na internet: rede de casa ou CGNAT da operadora (100.64.0.0/10).
bool isPrivateOrCgnat(const std::string& ip) {
    in_addr a{};
    if (inet_pton(AF_INET, ip.c_str(), &a) != 1) return false;
    uint32_t v = ntohl(a.s_addr);
    return (v >> 24) == 10 || (v >> 20) == 0xAC1 || (v >> 16) == 0xC0A8 || (v >> 22) == (100u << 2 | 1) ||
           (v >> 16) == 0xA9FE;
}

// ---------------------------------------------------------------------------
// STUN (RFC 5389): "servidor, de qual IP e porta você está me vendo?"
// ---------------------------------------------------------------------------
bool stunQuery(SOCKET s, const sockaddr_in& server, std::string& ip, int& port) {
    uint8_t req[20];
    stunBuildRequest(req);
    uint8_t buf[512];
    for (int attempt = 0; attempt < 3; attempt++) {
        sendto(s, (const char*)req, sizeof(req), 0, (const sockaddr*)&server, sizeof(server));
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
        while (std::chrono::steady_clock::now() < end) {
            int n = recv(s, (char*)buf, sizeof(buf), 0);
            if (n > 0 && stunParseResponse(buf, n, req + 8, ip, port)) return true;
        }
    }
    return false;
}

void runStun(RemoteInfo& info) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    DWORD to = 200;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    bind(s, (sockaddr*)&local, sizeof(local));

    const struct { const char* host; uint16_t port; } servers[] = {
        {"stun.l.google.com", 19302}, {"stun.cloudflare.com", 3478}, {"stun1.l.google.com", 19302}};
    int got = 0;
    for (auto& sv : servers) {
        if (got >= 2) break;
        sockaddr_in addr;
        if (!resolve4(sv.host, sv.port, addr)) continue;
        std::string ip;
        int port = 0;
        if (!stunQuery(s, addr, ip, port)) continue;
        if (got == 0) {
            std::lock_guard<std::mutex> lock(g_stunMutex);
            g_stunAddr = addr;
            g_haveStunAddr = true;
        }
        if (got == 0) {
            info.publicIp = ip;
            info.stunPort1 = port;
        } else {
            info.stunPort2 = port;
        }
        got++;
    }
    closesocket(s);
}

// ---------------------------------------------------------------------------
// HTTP mínimo (só para conversar com o roteador na rede de casa)
// ---------------------------------------------------------------------------
bool parseUrl(const std::string& url, std::string& host, int& port, std::string& path) {
    if (url.rfind("http://", 0) != 0) return false;
    size_t hs = 7, ps = url.find('/', hs);
    std::string hp = url.substr(hs, ps == std::string::npos ? std::string::npos : ps - hs);
    path = ps == std::string::npos ? "/" : url.substr(ps);
    size_t c = hp.find(':');
    host = hp.substr(0, c);
    port = c == std::string::npos ? 80 : atoi(hp.c_str() + c + 1);
    return !host.empty() && port > 0;
}

std::string dechunk(const std::string& body) {
    std::string out;
    size_t p = 0;
    while (p < body.size()) {
        size_t eol = body.find("\r\n", p);
        if (eol == std::string::npos) break;
        unsigned long n = strtoul(body.substr(p, eol - p).c_str(), nullptr, 16);
        if (n == 0) break;
        out += body.substr(eol + 2, n);
        p = eol + 2 + n + 2;
    }
    return out;
}

// Devolve o status HTTP (0 = falhou) e o corpo.
int httpRequest(const std::string& host, int port, const std::string& request, std::string& body,
                std::string* localIp = nullptr) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        sockaddr_in r;
        if (!resolve4(host.c_str(), (uint16_t)port, r)) return 0;
        addr = r;
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;
    DWORD to = 4000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&to, sizeof(to));
    if (connect(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
        closesocket(s);
        return 0;
    }
    if (localIp) {
        sockaddr_in me{};
        int ml = sizeof(me);
        getsockname(s, (sockaddr*)&me, &ml);
        *localIp = ipStr(me.sin_addr);
    }
    send(s, request.data(), (int)request.size(), 0);
    std::string resp;
    char buf[4096];
    int n;
    while ((n = recv(s, buf, sizeof(buf), 0)) > 0 && resp.size() < 512 * 1024) resp.append(buf, n);
    closesocket(s);

    size_t he = resp.find("\r\n\r\n");
    if (resp.rfind("HTTP/", 0) != 0 || he == std::string::npos) return 0;
    int status = atoi(resp.c_str() + resp.find(' ') + 1);
    std::string headers = lower(resp.substr(0, he));
    body = resp.substr(he + 4);
    if (headers.find("transfer-encoding: chunked") != std::string::npos) body = dechunk(body);
    return status;
}

// Valor de <tag>...</tag> (aceita prefixo de namespace, ex.: <m:tag>). Ignora maiúsculas/minúsculas.
std::string tagValue(const std::string& xml, const std::string& tag) {
    std::string lx = lower(xml), lt = lower(tag) + ">";
    size_t pos = 0;
    while ((pos = lx.find(lt, pos)) != std::string::npos) {
        if (pos > 0 && lx[pos - 1] == '<') break;
        if (pos > 0 && lx[pos - 1] == ':') {
            size_t lt0 = lx.rfind('<', pos);
            if (lt0 != std::string::npos && lx[lt0 + 1] != '/') break;
        }
        pos++;
    }
    if (pos == std::string::npos) return "";
    size_t s = pos + lt.size();
    size_t e = lx.find("</", s);
    if (e == std::string::npos) return "";
    std::string v = xml.substr(s, e - s);
    while (!v.empty() && isspace((unsigned char)v.back())) v.pop_back();
    while (!v.empty() && isspace((unsigned char)v.front())) v.erase(v.begin());
    return v;
}

// ---------------------------------------------------------------------------
// UPnP IGD: achar o roteador e pedir para encaminhar a porta
// ---------------------------------------------------------------------------
// Interfaces de rede com roteador (gateway): IP deste PC + IP do roteador. Pula VirtualBox e afins.
struct Iface { std::string localIp, gatewayIp; };
std::vector<Iface> gatewayInterfaces() {
    std::vector<Iface> out;
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buf(size);
    auto* addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG r = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
        r = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size);
    }
    if (r != NO_ERROR) return out;
    for (auto* a = addrs; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstGatewayAddress || !a->FirstUnicastAddress) continue;
        Iface f;
        f.localIp = ipStr(((sockaddr_in*)a->FirstUnicastAddress->Address.lpSockaddr)->sin_addr);
        f.gatewayIp = ipStr(((sockaddr_in*)a->FirstGatewayAddress->Address.lpSockaddr)->sin_addr);
        if (f.gatewayIp == "0.0.0.0" || f.localIp.rfind("169.254.", 0) == 0) continue;
        out.push_back(f);
    }
    return out;
}

std::vector<std::string> ssdpDiscover(const std::vector<Iface>& ifaces) {
    std::vector<std::string> locations;
    const char* targets[] = {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                             "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                             "urn:schemas-upnp-org:service:WANIPConnection:1",
                             "urn:schemas-upnp-org:service:WANPPPConnection:1",
                             "upnp:rootdevice"};
    // Uma busca por placa de rede (senão o Windows pode mandar tudo pela placa errada, ex.: VirtualBox),
    // pelo endereço de grupo (multicast) e também direto para o roteador.
    for (auto& f : ifaces) {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) continue;
        DWORD to = 200;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
        int ttl = 2;
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char*)&ttl, sizeof(ttl));
        sockaddr_in local{};
        local.sin_family = AF_INET;
        inet_pton(AF_INET, f.localIp.c_str(), &local.sin_addr);
        bind(s, (sockaddr*)&local, sizeof(local));
        in_addr ifAddr = local.sin_addr;
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (const char*)&ifAddr, sizeof(ifAddr));

        sockaddr_in mc{}, gw{};
        mc.sin_family = gw.sin_family = AF_INET;
        mc.sin_port = gw.sin_port = htons(1900);
        inet_pton(AF_INET, "239.255.255.250", &mc.sin_addr);
        inet_pton(AF_INET, f.gatewayIp.c_str(), &gw.sin_addr);

        for (int round = 0; round < 2 && locations.empty(); round++) {
            for (auto* st : targets) {
                std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
                                              "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + st + "\r\n\r\n";
                sendto(s, msg.data(), (int)msg.size(), 0, (sockaddr*)&mc, sizeof(mc));
                sendto(s, msg.data(), (int)msg.size(), 0, (sockaddr*)&gw, sizeof(gw));
            }
            auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
            char buf[2048];
            while (std::chrono::steady_clock::now() < end) {
                int n = recv(s, buf, sizeof(buf) - 1, 0);
                if (n <= 0) continue;
                std::string r(buf, n), lr = lower(r);
                size_t p = lr.find("\nlocation:");
                if (p == std::string::npos) continue;
                p += 10;
                size_t e = r.find("\r\n", p);
                std::string loc = r.substr(p, e - p);
                while (!loc.empty() && isspace((unsigned char)loc.front())) loc.erase(loc.begin());
                if (std::find(locations.begin(), locations.end(), loc) == locations.end()) locations.push_back(loc);
            }
        }
        closesocket(s);
        logf("[fora de casa] UPnP pela placa %s (roteador %s): %d resposta(s)\n", f.localIp.c_str(),
             f.gatewayIp.c_str(), (int)locations.size());
        if (!locations.empty()) break;
    }
    return locations;
}

// ---------------------------------------------------------------------------
// NAT-PMP (outro jeito de pedir porta, usado por alguns roteadores quando o UPnP não responde)
// ---------------------------------------------------------------------------
bool natpmp(const Iface& f, uint16_t port, int lifetime, std::string& wanIp) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    DWORD to = 250;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    sockaddr_in gw{};
    gw.sin_family = AF_INET;
    gw.sin_port = htons(5351);
    inet_pton(AF_INET, f.gatewayIp.c_str(), &gw.sin_addr);
    uint8_t buf[64];
    bool ok = false;
    // 1) IP externo
    uint8_t q[2] = {0, 0};
    for (int i = 0; i < 4 && !ok; i++) {
        sendto(s, (const char*)q, 2, 0, (sockaddr*)&gw, sizeof(gw));
        int n = recv(s, (char*)buf, sizeof(buf), 0);
        if (n >= 12 && buf[1] == 128 && buf[2] == 0 && buf[3] == 0) {
            in_addr a;
            std::memcpy(&a, buf + 8, 4);
            wanIp = ipStr(a);
            ok = true;
        }
    }
    if (!ok) { closesocket(s); return false; }
    // 2) abrir a porta UDP
    uint8_t m[12] = {0, 1, 0, 0, (uint8_t)(port >> 8), (uint8_t)port, (uint8_t)(port >> 8), (uint8_t)port,
                     (uint8_t)(lifetime >> 24), (uint8_t)(lifetime >> 16), (uint8_t)(lifetime >> 8), (uint8_t)lifetime};
    ok = false;
    for (int i = 0; i < 4 && !ok; i++) {
        sendto(s, (const char*)m, 12, 0, (sockaddr*)&gw, sizeof(gw));
        int n = recv(s, (char*)buf, sizeof(buf), 0);
        if (n >= 16 && buf[1] == 129 && buf[2] == 0 && buf[3] == 0) {
            uint16_t ext = (uint16_t)((buf[10] << 8) | buf[11]);
            ok = (ext == port);
        }
    }
    closesocket(s);
    return ok;
}

bool loadGateway(const std::string& location, Gateway& gw, bool firewall6 = false) {
    std::string host, path;
    int port;
    if (!parseUrl(location, host, port, path)) return false;
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nConnection: close\r\n\r\n";
    std::string xml, localIp;
    if (httpRequest(host, port, req, xml, &localIp) != 200) return false;

    // Procura o serviço de conexão WAN (o que sabe abrir portas).
    const char* wanted[] = {"urn:schemas-upnp-org:service:WANIPConnection:2",
                            "urn:schemas-upnp-org:service:WANIPConnection:1",
                            "urn:schemas-upnp-org:service:WANPPPConnection:1"};
    // Firewall IPv6 do roteador (abre "buraquinhos" para o sinal de ligar o PC chegar pela internet).
    const char* wantedFw[] = {"urn:schemas-upnp-org:service:WANIPv6FirewallControl:1"};
    std::string lx = lower(xml);
    std::vector<const char*> list = firewall6 ? std::vector<const char*>(std::begin(wantedFw), std::end(wantedFw))
                                              : std::vector<const char*>(std::begin(wanted), std::end(wanted));
    for (auto* w : list) {
        size_t p = lx.find(lower(w));
        if (p == std::string::npos) continue;
        size_t svcStart = lx.rfind("<service>", p);
        size_t svcEnd = lx.find("</service>", p);
        if (svcStart == std::string::npos || svcEnd == std::string::npos) continue;
        std::string svc = xml.substr(svcStart, svcEnd - svcStart);
        std::string ctrl = tagValue(svc, "controlURL");
        if (ctrl.empty()) continue;
        std::string base = tagValue(xml, "URLBase");
        std::string ch, cp;
        int cport;
        if (ctrl.rfind("http://", 0) == 0) {
            if (!parseUrl(ctrl, ch, cport, cp)) continue;
        } else if (!base.empty() && parseUrl(base, ch, cport, cp)) {
            cp = (ctrl[0] == '/') ? ctrl : "/" + ctrl;
        } else {
            ch = host;
            cport = port;
            cp = (ctrl[0] == '/') ? ctrl : "/" + ctrl;
        }
        gw.ok = true;
        gw.host = ch;
        gw.port = cport;
        gw.controlPath = cp;
        gw.serviceType = w;
        gw.localIp = localIp;
        return true;
    }
    return false;
}

// Chamada SOAP ao roteador. Devolve o status HTTP e a resposta.
int soap(const Gateway& gw, const std::string& action, const std::string& args, std::string& resp) {
    std::string body =
        "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" +
        action + " xmlns:u=\"" + gw.serviceType + "\">" + args + "</u:" + action + "></s:Body></s:Envelope>\r\n";
    std::string req = "POST " + gw.controlPath + " HTTP/1.1\r\nHost: " + gw.host + ":" + std::to_string(gw.port) +
                      "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + gw.serviceType + "#" +
                      action + "\"\r\nContent-Length: " + std::to_string(body.size()) +
                      "\r\nConnection: close\r\n\r\n" + body;
    return httpRequest(gw.host, gw.port, req, resp);
}

std::string upnpErrorText(const std::string& resp) {
    std::string code = tagValue(resp, "errorCode");
    std::string desc = tagValue(resp, "errorDescription");
    if (code == "718") return "a porta ja esta aberta para OUTRO aparelho da casa (718)";
    if (code == "606" || code == "401") return "o roteador nao deixa programas abrirem portas (" + code + ")";
    if (code.empty()) return "o roteador recusou o pedido";
    return "erro " + code + (desc.empty() ? "" : " - " + desc);
}

bool addMapping(const Gateway& gw, uint16_t port, std::string& error) {
    for (int lease : {3600, 0}) {  // alguns roteadores só aceitam "permanente" (0)
        std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
                           "</NewExternalPort><NewProtocol>UDP</NewProtocol><NewInternalPort>" + std::to_string(port) +
                           "</NewInternalPort><NewInternalClient>" + gw.localIp +
                           "</NewInternalClient><NewEnabled>1</NewEnabled>"
                           "<NewPortMappingDescription>Base Gamer</NewPortMappingDescription>"
                           "<NewLeaseDuration>" + std::to_string(lease) + "</NewLeaseDuration>";
        std::string resp;
        int st = soap(gw, "AddPortMapping", args, resp);
        if (st == 200) return true;
        if (st == 0) { error = "o roteador nao respondeu"; return false; }
        error = upnpErrorText(resp);
        if (tagValue(resp, "errorCode") != "725") return false;  // 725 = só aceita permanente: tenta com 0
    }
    return false;
}

void deleteMapping(const Gateway& gw, uint16_t port) {
    std::string resp;
    soap(gw, "DeletePortMapping",
         "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
             "</NewExternalPort><NewProtocol>UDP</NewProtocol>",
         resp);
}

bool g_natpmp = false;
Iface g_natpmpIf;

void runUpnp(RemoteInfo& info, uint16_t port) {
    g_gw = Gateway{};
    g_natpmp = false;
    auto ifaces = gatewayInterfaces();
    if (ifaces.empty()) {
        info.upnpError = "nenhuma placa de rede com roteador";
        return;
    }
    info.gatewayIp = ifaces[0].gatewayIp;
    auto locations = ssdpDiscover(ifaces);
    g_upnpLocations = locations;
    for (auto& loc : locations) {
        Gateway gw;
        if (loadGateway(loc, gw)) {
            g_gw = gw;
            info.gatewayIp = gw.host;
            break;
        }
        logf("[fora de casa] Aparelho UPnP sem servico de portas: %s\n", loc.c_str());
    }
    if (g_gw.ok) {
        info.upnpFound = true;
        std::string resp;
        if (soap(g_gw, "GetExternalIPAddress", "", resp) == 200) info.upnpWanIp = tagValue(resp, "NewExternalIPAddress");
        std::string err;
        info.upnpMapped = addMapping(g_gw, port, err);
        if (!info.upnpMapped) info.upnpError = err;
        return;
    }
    // Sem UPnP: tenta NAT-PMP.
    for (auto& f : ifaces) {
        std::string wan;
        if (natpmp(f, port, 3600, wan)) {
            g_natpmp = true;
            g_natpmpIf = f;
            info.upnpFound = true;
            info.upnpMapped = true;
            info.upnpWanIp = wan;
            info.method = "NAT-PMP";
            logf("[fora de casa] Porta aberta via NAT-PMP no roteador %s\n", f.gatewayIp.c_str());
            return;
        }
    }
    info.upnpError = locations.empty() ? "o roteador nao respondeu ao UPnP (provavelmente desligado nas configuracoes dele)"
                                       : "o roteador respondeu, mas sem o servico de abrir portas";
}

// ---------------------------------------------------------------------------
// IPv6 público
// ---------------------------------------------------------------------------
// Ligar o PC pelo celular de fora de casa: o sinal de acordar (pacote mágico, porta 9) vai pela internet até o
// IPv6 do PC. A placa de rede responde mesmo com o PC suspenso, mas o firewall IPv6 do roteador costuma barrar
// pacotes que chegam de fora. Pedimos a ele (UPnP) um "buraquinho" só para a porta 9 do PC, renovado a cada teste.
void runWakePinholes(RemoteInfo& info) {
    info.wakeIpv6 = false;
    if (info.ipv6.empty()) { info.wakeIpv6Note = "sem IPv6 nesta internet"; return; }
    if (!g_fw6.ok) {
        g_fw6 = Gateway{};
        for (auto& loc : g_upnpLocations)
            if (loadGateway(loc, g_fw6, true)) break;
    }
    if (!g_fw6.ok) {
        info.wakeIpv6Note = "o roteador nao oferece o controle de firewall IPv6 (UPnP)";
        return;
    }
    std::string resp;
    if (soap(g_fw6, "GetFirewallStatus", "", resp) == 200) {
        if (tagValue(resp, "FirewallEnabled") == "0") {
            info.wakeIpv6 = true;
            info.wakeIpv6Note = "o firewall IPv6 do roteador esta desligado (o sinal entra direto)";
            return;
        }
        if (tagValue(resp, "InboundPinholeAllowed") == "0") {
            info.wakeIpv6Note = "o roteador nao deixa abrir caminho IPv6 (desligado nas configuracoes dele)";
            return;
        }
    }
    int ok = 0;
    std::string err;
    for (auto& ip : info.ipv6) {
        auto it = g_pinholes.find(ip);
        if (it != g_pinholes.end()) {
            std::string r2;
            if (soap(g_fw6, "UpdatePinhole", "<UniqueID>" + it->second + "</UniqueID><NewLeaseTime>86400</NewLeaseTime>", r2) == 200) {
                ok++;
                continue;
            }
            g_pinholes.erase(it);
        }
        std::string args = "<RemoteHost></RemoteHost><RemotePort>0</RemotePort><InternalClient>" + ip +
                           "</InternalClient><InternalPort>9</InternalPort><Protocol>17</Protocol>"
                           "<LeaseTime>86400</LeaseTime>";
        std::string r3;
        if (soap(g_fw6, "AddPinhole", args, r3) == 200) {
            g_pinholes[ip] = tagValue(r3, "UniqueID");
            ok++;
        } else {
            err = upnpErrorText(r3);
        }
    }
    info.wakeIpv6 = ok > 0;
    info.wakeIpv6Note = ok > 0 ? "caminho IPv6 aberto no roteador (porta 9)" : "o roteador recusou abrir o caminho IPv6: " + err;
}

void runIpv6(RemoteInfo& info) {
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buf(size);
    auto* addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG r = GetAdaptersAddresses(AF_INET6, flags, nullptr, addrs, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
        r = GetAdaptersAddresses(AF_INET6, flags, nullptr, addrs, &size);
    }
    if (r != NO_ERROR) return;
    for (auto* a = addrs; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL)
            continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            auto* s6 = (sockaddr_in6*)u->Address.lpSockaddr;
            const uint8_t* b = s6->sin6_addr.s6_addr;
            if ((b[0] & 0xE0) != 0x20) continue;  // só 2000::/3 (endereços públicos)
            if (u->SuffixOrigin == IpSuffixOriginRandom) continue;  // pula os temporários
            char ip[INET6_ADDRSTRLEN] = {};
            inet_ntop(AF_INET6, &s6->sin6_addr, ip, sizeof(ip));
            info.ipv6.push_back(ip);
        }
    }
    if (info.ipv6.empty()) return;
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET6;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo("stun.l.google.com", nullptr, &hints, &res) == 0 && res) {
        std::lock_guard<std::mutex> lock(g_stunMutex);
        g_stunAddr6 = *(sockaddr_in6*)res->ai_addr;
        g_stunAddr6.sin6_port = htons(19302);
        g_haveStunAddr6 = true;
        freeaddrinfo(res);
    }
}

// ---------------------------------------------------------------------------
// Conclusão em português
// ---------------------------------------------------------------------------
void conclude(RemoteInfo& info, uint16_t port) {
    // CGNAT/rede dupla: o roteador acha que tem um IP que não é o que a internet vê.
    if (!info.upnpWanIp.empty() && (isPrivateOrCgnat(info.upnpWanIp) ||
                                    (!info.publicIp.empty() && info.upnpWanIp != info.publicIp)))
        info.cgnat = true;

    std::string s;
    if (info.publicIp.empty()) {
        s = "Sem resposta da internet (STUN). PC sem internet ou firewall bloqueando.";
    } else if (info.upnpMapped && !info.cgnat) {
        info.publicAddr = info.publicIp + ":" + std::to_string(port);
        s = "PRONTO: porta aberta no roteador. Fora de casa o celular entra por " + info.publicAddr + ".";
    } else if (info.cgnat) {
        s = "CGNAT (a operadora divide o IP " + info.publicIp + "). Abrir porta nao adianta: o celular entra pelo " +
            "ponto de encontro (ntfy.sh), que fura o bloqueio.";
    } else if (!info.upnpFound) {
        s = "Roteador nao abriu a porta (" + info.upnpError + "). O celular tenta pelo ponto de encontro (ntfy.sh).";
    } else {
        s = "Roteador encontrado, mas nao abriu a porta: " + info.upnpError + ".";
    }

    s += "\r\nIP publico: " + (info.publicIp.empty() ? std::string("?") : info.publicIp);
    if (info.stunPort1 && info.stunPort2)
        s += info.stunPort1 == info.stunPort2 ? "  |  NAT amigavel (porta fixa)" : "  |  NAT muda a porta por destino";
    s += "  |  IPv6: " + (info.ipv6.empty() ? std::string("nao tem") : "tem (" + info.ipv6[0] + ")");
    info.rendezvous = !info.publicIp.empty();
    info.summary = s;
    info.done = true;
}

void worker() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    while (g_running) {
        RemoteInfo info;
        info.summary = "Testando a internet da casa...";
        publish(info);

        runStun(info);
        runUpnp(info, g_port);
        runIpv6(info);
        runWakePinholes(info);
        conclude(info, g_port);
        publish(info);
        logf("[fora de casa] %s\n", info.summary.c_str());
        if (!info.upnpWanIp.empty()) logf("[fora de casa] Roteador diz que o IP dele e %s\n", info.upnpWanIp.c_str());
        if (info.stunPort1) logf("[fora de casa] Portas vistas pela internet: %d / %d\n", info.stunPort1, info.stunPort2);
        logf("[ligar pelo celular] IPv6: %s\n", info.wakeIpv6Note.c_str());

        // Espera 20 min (ou o botão "Testar de novo") e renova.
        std::unique_lock<std::mutex> lock(g_cvMutex);
        g_cv.wait_for(lock, std::chrono::minutes(20), [] { return !g_running || g_retest.load(); });
        g_retest = false;
    }
    if (g_gw.ok) deleteMapping(g_gw, g_port);
    if (g_natpmp) { std::string w; natpmp(g_natpmpIf, g_port, 0, w); }  // tempo 0 = fechar
    WSACleanup();
}


// ---------------------------------------------------------------------------
// Ponto de encontro (fora de casa sem abrir porta, funciona até com CGNAT)
//
// O celular (pelos dados móveis) e o PC não conseguem se achar sozinhos: nenhum sabe o endereço do
// outro na internet. Usamos o ntfy.sh (serviço gratuito e público de mensagens, sem conta) como
// "quadro de recados":
//  1. cada celular autorizado tem um canal secreto: "bg" + HMAC(chave do celular, "BG-TOPIC");
//  2. o celular descobre o próprio endereço público (STUN) e deixa no canal: R1 <nonce> <endereço cifrado> <assinatura>;
//  3. o PC (que fica escutando os canais) confere a assinatura e responde com o endereço público dele (P1 ...);
//  4. os dois mandam pacotes um para o outro ao mesmo tempo ("hole punching") e o caminho abre;
//  5. daí em diante é a conexão normal (autenticação + vídeo), direto entre os dois — o ntfy não vê o jogo.
// Os endereços vão cifrados com a chave do celular: o ntfy só vê texto embaralhado.
// ---------------------------------------------------------------------------
std::wstring wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }

std::vector<uint8_t> hexBytes(const std::string& h) {
    std::vector<uint8_t> out;
    if (h.size() % 2) return out;
    for (size_t i = 0; i < h.size(); i += 2) {
        unsigned v;
        if (sscanf(h.c_str() + i, "%2x", &v) != 1) return {};
        out.push_back((uint8_t)v);
    }
    return out;
}

std::string topicFor(const uint8_t key[KEY_SIZE]) {
    uint8_t mac[32];
    hmacSha256(key, KEY_SIZE, {bytesOf("BG-TOPIC")}, mac);
    return "bg" + toHex(mac, 12);
}

HINTERNET g_http = nullptr;

HINTERNET httpSession() {
    if (!g_http) {
        g_http = WinHttpOpen(L"BaseGamer/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS, 0);
        if (g_http) WinHttpSetTimeouts(g_http, 10000, 10000, 10000, 70000);
    }
    return g_http;
}

bool ntfyPost(const std::string& topic, const std::string& body) {
    HINTERNET ses = httpSession();
    if (!ses) return false;
    HINTERNET con = WinHttpConnect(ses, L"ntfy.sh", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!con) return false;
    HINTERNET req = WinHttpOpenRequest(con, L"POST", wide("/" + topic).c_str(), nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    bool ok = false;
    if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, (LPVOID)body.data(), (DWORD)body.size(),
                                  (DWORD)body.size(), 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &sz, WINHTTP_NO_HEADER_INDEX);
        ok = status == 200;
    }
    if (req) WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    return ok;
}

std::string jsonStr(const std::string& line, const char* key) {
    std::string k = std::string("\"") + key + "\":\"";
    size_t p = line.find(k);
    if (p == std::string::npos) return "";
    p += k.size();
    size_t e = line.find('"', p);
    return e == std::string::npos ? "" : line.substr(p, e - p);
}

long long jsonNum(const std::string& line, const char* key) {
    std::string k = std::string("\"") + key + "\":";
    size_t p = line.find(k);
    return p == std::string::npos ? 0 : atoll(line.c_str() + p + k.size());
}

struct RdvDevice { std::string name; uint8_t key[KEY_SIZE]; };

void punchLater(sockaddr_in6 to) {
    // ~6 s de "batidas" (a cada 100 ms): o celular começa a mandar quase ao mesmo tempo.
    std::thread([to] {
        for (int i = 0; i < 60 && g_running; i++) {
            {
                std::lock_guard<std::mutex> lock(g_srvMutex);
                if (g_srv) g_srv->punch(to);
            }
            Sleep(100);
        }
    }).detach();
}

// Pedaço de "máscara" (até 32 bytes por bloco) para cifrar os endereços no ntfy.sh.
std::vector<uint8_t> rdvPad(const uint8_t* key, const char* label, const std::vector<uint8_t>& nonce, size_t len) {
    std::vector<uint8_t> out;
    for (uint8_t i = 0; out.size() < len; i++) {
        uint8_t b[32];
        hmacSha256(key, KEY_SIZE, {bytesOf(label), {nonce.data(), nonce.size()}, {&i, 1}}, b);
        out.insert(out.end(), b, b + 32);
    }
    out.resize(len);
    return out;
}

// Endereços pelos quais o celular pode tentar chegar neste PC (os que existirem):
//  1. o público IPv4 (visto pelo STUN) — o caminho normal;
//  2. o do roteador dentro da operadora (ex.: 100.66.x.x) + porta aberta por UPnP — resolve quando o celular
//     está em outra casa da MESMA operadora com CGNAT (a operadora não deixa um cliente falar com o outro pelo
//     IP público, mas às vezes deixa pelo endereço interno);
//  3. o IPv6 — sem CGNAT, cada aparelho tem endereço próprio.
std::vector<std::string> pcCandidates(std::string& v4) {
    std::vector<std::string> c;
    std::string v6;
    for (int i = 0; i < 20 && v4.empty(); i++) {  // espera o STUN da porta do jogo (até 2 s)
        {
            std::lock_guard<std::mutex> lock(g_srvMutex);
            if (g_srv) { v4 = g_srv->publicEndpoint(); v6 = g_srv->publicEndpoint6(); }
        }
        if (v4.empty()) Sleep(100);
    }
    if (!v4.empty()) c.push_back(v4);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_info.cgnat && g_info.upnpMapped && !g_info.upnpWanIp.empty() && isPrivateOrCgnat(g_info.upnpWanIp))
            c.push_back(g_info.upnpWanIp + ":" + std::to_string(g_port));
    }
    if (!v6.empty()) c.push_back(v6);
    return c;
}

void handleRendezvous(const std::string& line, const std::map<std::string, RdvDevice>& byTopic,
                      std::set<std::string>& seen) {
    if (jsonStr(line, "event") != "message") return;
    auto it = byTopic.find(jsonStr(line, "topic"));
    if (it == byTopic.end()) return;
    std::string msg = jsonStr(line, "message");
    // R1 = celular antigo (só um endereço); R2 = vários endereços. As nossas respostas (P1/P2) também chegam aqui.
    bool v2 = msg.rfind("R2 ", 0) == 0;
    if (!v2 && msg.rfind("R1 ", 0) != 0) return;
    long long t = jsonNum(line, "time");
    if (t && llabs((long long)time(nullptr) - t) > 300) return;  // recado velho

    char nonceHex[64] = {}, encHex[400] = {}, macHex[64] = {};
    if (sscanf(msg.c_str() + 3, "%63s %399s %63s", nonceHex, encHex, macHex) != 3) return;
    auto nonce = hexBytes(nonceHex), enc = hexBytes(encHex), mac = hexBytes(macHex);
    if (nonce.size() != 16 || enc.empty() || enc.size() > (v2 ? 160u : 40u) || mac.size() != 16) return;
    if (!seen.insert(nonceHex).second) return;  // repetido
    const uint8_t* key = it->second.key;
    const std::string& name = it->second.name;

    uint8_t expect[32];
    hmacSha256(key, KEY_SIZE, {bytesOf(v2 ? "BG-RDV2" : "BG-RDV"), {nonce.data(), 16}, {enc.data(), enc.size()}}, expect);
    if (!constantTimeEqual(expect, mac.data(), 16)) {
        logf("[fora de casa] Recado com assinatura errada no canal de %s (ignorado)\n", name.c_str());
        return;
    }
    std::string phoneText;
    if (v2) {
        auto pad = rdvPad(key, "BG-RDV2-ENC", nonce, enc.size());
        for (size_t i = 0; i < enc.size(); i++) phoneText += (char)(enc[i] ^ pad[i]);
    } else {
        uint8_t pad[32];
        hmacSha256(key, KEY_SIZE, {bytesOf("BG-RDV-ENC"), {nonce.data(), 16}}, pad);
        for (size_t i = 0; i < enc.size() && i < 32; i++) phoneText += (char)(enc[i] ^ pad[i]);
    }
    // Endereços do celular, separados por vírgula.
    std::vector<sockaddr_in6> phone;
    size_t pos = 0;
    while (pos <= phoneText.size() && phone.size() < 4) {
        size_t comma = phoneText.find(',', pos);
        std::string ep = phoneText.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        sockaddr_in6 a;
        if (parseEndpoint(ep, a)) phone.push_back(a);
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    if (phone.empty()) return;

    std::string v4;
    auto mine = pcCandidates(v4);
    if (mine.empty() || (!v2 && v4.empty())) {
        logf("[fora de casa] %s chamou pela internet, mas o PC ainda nao sabe o proprio endereco\n", name.c_str());
        return;
    }
    std::string mineText;
    for (auto& m : mine) mineText += (mineText.empty() ? "" : ",") + m;
    logf("[fora de casa] %s chamou pela internet (de %s). Abrindo caminho de %s...\n", name.c_str(),
         phoneText.c_str(), (v2 ? mineText : v4).c_str());

    // Começa a "furar" antes de responder: quando o celular receber a resposta, o caminho do PC já está aberto.
    for (auto& a : phone) punchLater(a);

    std::string reply;
    if (v2) {
        std::vector<uint8_t> enc2(mineText.begin(), mineText.end());
        auto pad2 = rdvPad(key, "BG-RDV2-ENC-PC", nonce, enc2.size());
        for (size_t i = 0; i < enc2.size(); i++) enc2[i] ^= pad2[i];
        uint8_t mac2[32];
        hmacSha256(key, KEY_SIZE, {bytesOf("BG-RDV2-PC"), {nonce.data(), 16}, {enc2.data(), enc2.size()}}, mac2);
        reply = "P2 " + std::string(nonceHex) + " " + toHex(enc2.data(), enc2.size()) + " " + toHex(mac2, 16);
    } else {
        uint8_t pad2[32], mac2[32];
        hmacSha256(key, KEY_SIZE, {bytesOf("BG-RDV-ENC-PC"), {nonce.data(), 16}}, pad2);
        std::vector<uint8_t> enc2(v4.size());
        for (size_t i = 0; i < v4.size() && i < 32; i++) enc2[i] = (uint8_t)v4[i] ^ pad2[i];
        hmacSha256(key, KEY_SIZE, {bytesOf("BG-RDV-PC"), {nonce.data(), 16}, {enc2.data(), enc2.size()}}, mac2);
        reply = "P1 " + std::string(nonceHex) + " " + toHex(enc2.data(), enc2.size()) + " " + toHex(mac2, 16);
    }
    if (!ntfyPost(it->first, reply)) logf("[fora de casa] Nao consegui responder pelo ntfy.sh\n");
}

void rendezvousWorker() {
    std::set<std::string> seen;
    while (g_running) {
        auto devices = loadDevices();
        unsigned version = devicesVersion();
        std::map<std::string, RdvDevice> byTopic;
        std::string path;
        for (auto& d : devices) {
            RdvDevice rd;
            rd.name = d.name;
            if (!fromHex(d.keyHex, rd.key, KEY_SIZE)) continue;
            std::string t = topicFor(rd.key);
            byTopic[t] = rd;
            path += (path.empty() ? "/" : ",") + t;
        }
        bool readable = false;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            readable = g_info.rendezvous;
        }
        if (byTopic.empty() || !readable) {
            std::unique_lock<std::mutex> lock(g_cvMutex);
            g_cv.wait_for(lock, std::chrono::seconds(5), [] { return !g_running.load(); });
            continue;
        }
        path += "/json";

        HINTERNET ses = httpSession();
        HINTERNET con = ses ? WinHttpConnect(ses, L"ntfy.sh", INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
        HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", wide(path).c_str(), nullptr, WINHTTP_NO_REFERER,
                                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                            : nullptr;
        bool opened = req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                      WinHttpReceiveResponse(req, nullptr);
        if (opened) {
            {
                std::lock_guard<std::mutex> lock(g_rdvReqMutex);
                g_rdvReq = req;
            }
            logf("[fora de casa] Ponto de encontro ligado (%d celular(es) podem chamar pela internet)\n",
                 (int)byTopic.size());
            std::string pending;
            char buf[4096];
            while (g_running && devicesVersion() == version) {
                DWORD avail = 0, got = 0;
                if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
                if (!WinHttpReadData(req, buf, avail < sizeof(buf) ? avail : sizeof(buf), &got) || got == 0) break;
                pending.append(buf, got);
                size_t nl;
                while ((nl = pending.find('\n')) != std::string::npos) {
                    handleRendezvous(pending.substr(0, nl), byTopic, seen);
                    pending.erase(0, nl + 1);
                }
                if (seen.size() > 1000) seen.clear();
            }
        }
        bool closedByStop;
        {
            std::lock_guard<std::mutex> lock(g_rdvReqMutex);
            closedByStop = opened && g_rdvReq != req;  // stopRemote já fechou
            g_rdvReq = nullptr;
        }
        if (req && !closedByStop) WinHttpCloseHandle(req);
        if (con) WinHttpCloseHandle(con);
        if (!g_running) break;
        if (!opened) logf("[fora de casa] Nao consegui ligar no ntfy.sh (sem internet?). Tentando de novo...\n");
        std::unique_lock<std::mutex> lock(g_cvMutex);
        g_cv.wait_for(lock, std::chrono::seconds(opened ? 1 : 10), [] { return !g_running.load(); });
    }
}

}  // namespace

void setActiveServer(UdpServer* s) {
    std::lock_guard<std::mutex> lock(g_srvMutex);
    g_srv = s;
}

bool stunServerAddr(sockaddr_in& out) {
    std::lock_guard<std::mutex> lock(g_stunMutex);
    if (!g_haveStunAddr) return false;
    out = g_stunAddr;
    return true;
}

bool stunServerAddr6(sockaddr_in6& out) {
    std::lock_guard<std::mutex> lock(g_stunMutex);
    if (!g_haveStunAddr6) return false;
    out = g_stunAddr6;
    return true;
}

void startRemote(uint16_t port) {
    if (g_running) return;
    g_port = port;
    g_running = true;
    g_thread = std::thread(worker);
    g_rdvThread = std::thread(rendezvousWorker);
}

void stopRemote() {
    if (!g_running) return;
    {
        std::lock_guard<std::mutex> lock(g_cvMutex);
        g_running = false;
    }
    g_cv.notify_all();
    {
        // Cancela a escuta do ntfy.sh (senão a thread ficaria presa esperando a próxima mensagem).
        std::lock_guard<std::mutex> lock(g_rdvReqMutex);
        if (g_rdvReq) {
            WinHttpCloseHandle(g_rdvReq);
            g_rdvReq = nullptr;
        }
    }
    if (g_thread.joinable()) g_thread.join();
    if (g_rdvThread.joinable()) g_rdvThread.join();
    {
        // Sem "jogar fora de casa": a porta do jogo também para de falar com os servidores STUN.
        std::lock_guard<std::mutex> lock(g_stunMutex);
        g_haveStunAddr = false;
        g_haveStunAddr6 = false;
    }
}

void retestRemote() {
    {
        std::lock_guard<std::mutex> lock(g_cvMutex);
        g_retest = true;
    }
    g_cv.notify_all();
}

RemoteInfo remoteInfo() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_info;
}

unsigned remoteVersion() { return g_version.load(); }

std::string remotePublicAddr() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_info.publicAddr;
}

}  // namespace bg
