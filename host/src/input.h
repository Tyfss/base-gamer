#pragma once
// Injeta no Windows os comandos que chegam do celular.
//  - Modo principal: controle de Xbox 360 virtual (driver ViGEmBus, o mesmo usado pelo DS4Windows).
//  - Modo reserva: se o driver não estiver instalado, simula teclado (funciona em jogos que aceitam teclado).
#include <cstdint>
#include <mutex>

namespace bg {

struct GamepadState {
    uint16_t buttons = 0;  // bits do XInput
    uint8_t leftTrigger = 0;
    uint8_t rightTrigger = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    bool operator==(const GamepadState&) const = default;
};

// Bits dos botões (iguais ao XInput / ViGEm)
enum : uint16_t {
    BTN_DPAD_UP = 0x0001,
    BTN_DPAD_DOWN = 0x0002,
    BTN_DPAD_LEFT = 0x0004,
    BTN_DPAD_RIGHT = 0x0008,
    BTN_START = 0x0010,
    BTN_BACK = 0x0020,
    BTN_LEFT_THUMB = 0x0040,
    BTN_RIGHT_THUMB = 0x0080,
    BTN_LB = 0x0100,
    BTN_RB = 0x0200,
    BTN_A = 0x1000,
    BTN_B = 0x2000,
    BTN_X = 0x4000,
    BTN_Y = 0x8000,
};

class InputInjector {
public:
    ~InputInjector();
    // Tenta o controle virtual; se não der, usa teclado. Sempre retorna algo utilizável.
    void init();
    void apply(const GamepadState& s);
    // Solta tudo (usado quando o celular desconecta): controle, botões do mouse e teclas.
    void reset();

    // ---- mouse e teclado do celular ----
    // Área da tela transmitida dentro da área de trabalho do Windows (para a posição absoluta do mouse).
    void setScreenRect(int left, int top, int width, int height);
    // botões = estado (bit0 esq, bit1 dir, bit2 meio). absolute: ax/ay de 0 a 65535 na tela transmitida.
    void mouse(uint8_t buttons, int dx, int dy, int wheel, int hwheel, bool absolute, uint16_t ax, uint16_t ay);
    // kind: 0 = tecla desce, 1 = sobe, 2 = caractere UTF-16, 3 = toca a tecla (desce e sobe).
    void key(uint8_t kind, uint16_t code);
    bool usingVirtualPad() const { return pad_ != nullptr; }

private:
    void applyKeyboard(const GamepadState& s);

    std::mutex mutex_;
    void* client_ = nullptr;  // PVIGEM_CLIENT
    void* pad_ = nullptr;     // PVIGEM_TARGET
    GamepadState last_;
    uint32_t keysDown_ = 0;   // modo teclado: quais teclas da tabela estão pressionadas
    void sendVk(uint16_t vk, bool down);
    void releaseMouseKeyboard();
    uint8_t mouseButtons_ = 0;
    bool heldVk_[256] = {};   // teclas que o celular deixou apertadas
    int scrLeft_ = 0, scrTop_ = 0, scrW_ = 1920, scrH_ = 1080;
};

}  // namespace bg
