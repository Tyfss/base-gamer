#pragma once
// Tela virtual (Virtual Display Driver, instalada junto com o Base Gamer).
//  - Automático: fica desligada enquanto houver um monitor de verdade conectado e é ligada quando todos
//    somem (ex.: monitor desligado), para o PC continuar tendo uma tela para transmitir.
//  - Sempre ligada: duas telas virtuais. A 1ª recebe o jogo quando os monitores estão desligados; a 2ª é a
//    "tela de transmissão" (ex.: projetor do OBS para jogos que bloqueiam a captura) e é a que o Base Gamer
//    transmite.
#include <string>

namespace bg {
void startVirtualDisplayManager();
void stopVirtualDisplayManager();
void setVirtualDisplayAlways(bool on);
// No modo "sempre ligada": nome da tela que deve ser transmitida (ex.: \\.\DISPLAY5). Vazio = escolha normal.
std::wstring virtualCaptureDisplay();
}  // namespace bg
