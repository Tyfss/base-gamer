#pragma once
#include <string>

namespace bg {
// Pedido do celular: "suspender", "desligar" ou "reiniciar" o PC (espera 2 s para o aviso chegar ao celular).
void powerAction(const std::string& action);
}  // namespace bg
