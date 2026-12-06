#pragma once
// Registro (log) do Base Gamer Host: vai para a janela ("detalhes") e para o arquivo log.txt
// na pasta do programa (útil para diagnosticar problemas sem precisar do prompt).
#include <string>
#include <vector>

namespace bg {

void logInit();                       // abre/limpa o log.txt
void logf(const char* fmt, ...);      // igual ao printf
std::vector<std::string> logTail(size_t maxLines);  // últimas linhas (para a janela)
unsigned logVersion();                // muda a cada nova linha (a janela só redesenha quando muda)

}  // namespace bg
