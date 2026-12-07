#pragma once
// Fase 4 — jogar fora de casa.
// Descobre como a internet da casa chega no PC e prepara o caminho para o celular entrar pelos dados móveis:
//  - STUN (servidores públicos do Google/Cloudflare): qual é o IP público e como o roteador trata as portas;
//  - UPnP: pede ao roteador para encaminhar a porta UDP do Base Gamer para este PC (e renova sozinho);
//  - CGNAT: se a operadora coloca várias casas atrás do mesmo IP (aí abrir porta não adianta);
//  - IPv6: se o PC tem endereço IPv6 público (caminho alternativo).
// Roda numa thread própria; a janela só lê o resultado.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdint>
#include <string>
#include <vector>

namespace bg {

struct RemoteInfo {
    bool done = false;              // terminou o primeiro teste
    std::string publicIp;           // visto pela internet (STUN)
    int stunPort1 = 0, stunPort2 = 0;  // porta vista por dois servidores diferentes (igual = NAT "amigável")
    bool upnpFound = false;
    std::string gatewayIp;          // IP do roteador (página de configuração)
    std::string method = "UPnP";    // como a porta foi aberta
    std::string upnpWanIp;          // IP que o roteador acha que tem
    bool upnpMapped = false;
    std::string upnpError;
    bool cgnat = false;
    bool rendezvous = false;        // ponto de encontro pela internet ligado (funciona mesmo com CGNAT)
    std::vector<std::string> ipv6;
    std::string publicAddr;         // "ip:porta" para o celular usar fora de casa (vazio = ainda não dá)
    std::string summary;            // texto para a janela
    bool wakeIpv6 = false;          // dá para ligar o PC de fora de casa pelo IPv6 (caminho aberto no roteador)
    std::string wakeIpv6Note;       // explicação curta
};

// Começa o teste (e mantém a porta aberta no roteador, renovando a cada 20 min).
void startRemote(uint16_t port);
// Fecha a porta no roteador (ao sair do programa).
void stopRemote();
// Refaz o teste (botão "Testar de novo").
void retestRemote();

RemoteInfo remoteInfo();
unsigned remoteVersion();       // muda quando o resultado muda
std::string remotePublicAddr();  // atalho, usado na resposta da descoberta

class UdpServer;
// O motor avisa qual servidor UDP está ativo (nullptr ao parar): o ponto de encontro usa para "furar" o NAT.
void setActiveServer(UdpServer* s);
// Servidor STUN já resolvido (para o servidor UDP manter o endereço público vivo). false = ainda não.
bool stunServerAddr(sockaddr_in& out);
// Mesmo servidor STUN pelo IPv6 (false = sem IPv6).
bool stunServerAddr6(sockaddr_in6& out);

}  // namespace bg
