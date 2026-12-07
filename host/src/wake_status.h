#pragma once
#include <string>

namespace bg {
// Situação do "ligar o PC pelo celular" (Wake-on-LAN) neste PC.
struct WakeStatus {
    std::wstring nic;          // placa de rede com cabo conectada (vazio = nenhuma)
    bool armed = false;        // o Windows deixa essa placa acordar o PC
    std::wstring boardMaker;   // fabricante da placa-mãe
    std::wstring boardModel;
};
// Lê a situação (demora ~1 s: chama o powercfg). Chamar fora da thread da janela.
WakeStatus readWakeStatus();
// Roda o script que prepara a placa de rede (pede permissão de administrador). Espera terminar.
bool prepareWake();
// Passo a passo da BIOS para a marca da placa-mãe.
std::wstring biosGuide(const std::wstring& maker);
}  // namespace bg
