#include <windows.h>
#include "input.h"
#include "log.h"
#include "ViGEm/Client.h"
#include <cstdio>

extern "C" DWORD bg_vigem_wait_error;  // definido no ViGEmClient.cpp (correção do Base Gamer)

namespace bg {

// ---------------------------------------------------------------------------
// Modo reserva (teclado): tabela "condição do controle -> tecla".
// Usamos scan codes porque os jogos leem a tecla física, não o caractere.
// ---------------------------------------------------------------------------
struct KeyRule {
    const char* desc;
    WORD scan;
    bool extended;
    bool (*active)(const GamepadState&);
};

constexpr int16_t STICK_THRESHOLD = 16000;  // ~50% do analógico

static const KeyRule KEY_RULES[] = {
    {"Analogico esq. cima -> W", 0x11, false, [](const GamepadState& s) { return s.ly > STICK_THRESHOLD; }},
    {"Analogico esq. baixo -> S", 0x1F, false, [](const GamepadState& s) { return s.ly < -STICK_THRESHOLD; }},
    {"Analogico esq. esquerda -> A", 0x1E, false, [](const GamepadState& s) { return s.lx < -STICK_THRESHOLD; }},
    {"Analogico esq. direita -> D", 0x20, false, [](const GamepadState& s) { return s.lx > STICK_THRESHOLD; }},
    {"D-pad cima -> Seta cima", 0x48, true, [](const GamepadState& s) { return (s.buttons & BTN_DPAD_UP) != 0; }},
    {"D-pad baixo -> Seta baixo", 0x50, true, [](const GamepadState& s) { return (s.buttons & BTN_DPAD_DOWN) != 0; }},
    {"D-pad esquerda -> Seta esq.", 0x4B, true, [](const GamepadState& s) { return (s.buttons & BTN_DPAD_LEFT) != 0; }},
    {"D-pad direita -> Seta dir.", 0x4D, true, [](const GamepadState& s) { return (s.buttons & BTN_DPAD_RIGHT) != 0; }},
    {"A -> Espaco", 0x39, false, [](const GamepadState& s) { return (s.buttons & BTN_A) != 0; }},
    {"B -> Q", 0x10, false, [](const GamepadState& s) { return (s.buttons & BTN_B) != 0; }},
    {"X -> E", 0x12, false, [](const GamepadState& s) { return (s.buttons & BTN_X) != 0; }},
    {"Y -> R", 0x13, false, [](const GamepadState& s) { return (s.buttons & BTN_Y) != 0; }},
    {"LB -> Shift", 0x2A, false, [](const GamepadState& s) { return (s.buttons & BTN_LB) != 0; }},
    {"RB -> F", 0x21, false, [](const GamepadState& s) { return (s.buttons & BTN_RB) != 0; }},
    {"LT -> C", 0x2E, false, [](const GamepadState& s) { return s.leftTrigger > 128; }},
    {"RT -> V", 0x2F, false, [](const GamepadState& s) { return s.rightTrigger > 128; }},
    {"Start -> Esc", 0x01, false, [](const GamepadState& s) { return (s.buttons & BTN_START) != 0; }},
    {"Back -> Tab", 0x0F, false, [](const GamepadState& s) { return (s.buttons & BTN_BACK) != 0; }},
};
constexpr int KEY_RULE_COUNT = sizeof(KEY_RULES) / sizeof(KEY_RULES[0]);
static_assert(KEY_RULE_COUNT <= 32, "keysDown_ tem 32 bits");

InputInjector::~InputInjector() {
    reset();
    if (pad_) {
        vigem_target_remove((PVIGEM_CLIENT)client_, (PVIGEM_TARGET)pad_);
        vigem_target_free((PVIGEM_TARGET)pad_);
        pad_ = nullptr;
    }
    if (client_) {
        vigem_disconnect((PVIGEM_CLIENT)client_);
        vigem_free((PVIGEM_CLIENT)client_);
        client_ = nullptr;
    }
}

void InputInjector::init() {
    PVIGEM_CLIENT client = vigem_alloc();
    if (client) {
        VIGEM_ERROR err = vigem_connect(client);
        if (VIGEM_SUCCESS(err)) {
            PVIGEM_TARGET pad = vigem_target_x360_alloc();
            err = vigem_target_add(client, pad);
            if (VIGEM_SUCCESS(err)) {
                client_ = client;
                pad_ = pad;
                if (bg_vigem_wait_error)
                    logf("[controle] Aviso: o driver nao confirmou o controle (erro %lu), seguindo assim mesmo.\n",
                                (unsigned long)bg_vigem_wait_error);
                // Teste: manda um estado neutro. Se o driver recusar, voltamos para o teclado.
                XUSB_REPORT report;
                XUSB_REPORT_INIT(&report);
                VIGEM_ERROR upd = VIGEM_ERROR_NONE;
                for (int i = 0; i < 20; i++) {  // até ~1 s para o Windows terminar de instalar o controle
                    upd = vigem_target_x360_update(client, pad, report);
                    if (VIGEM_SUCCESS(upd)) break;
                    Sleep(50);
                }
                if (VIGEM_SUCCESS(upd)) {
                    logf("[controle] Controle de Xbox 360 virtual criado (ViGEmBus). Os jogos vao ver um controle conectado.\n");
                    return;
                }
                logf("[controle] O controle virtual nao aceitou comandos (erro 0x%08X).\n", (unsigned)upd);
                vigem_target_remove(client, pad);
                vigem_target_free(pad);
                client_ = nullptr;
                pad_ = nullptr;
                vigem_disconnect(client);
                vigem_free(client);
                client = nullptr;
                goto keyboard;
            }
            logf("[controle] Falha ao criar o controle virtual (erro 0x%08X).\n", (unsigned)err);
            vigem_target_free(pad);
            vigem_disconnect(client);
        } else {
            logf("[controle] Driver ViGEmBus nao encontrado (erro 0x%08X).\n", (unsigned)err);
        }
        vigem_free(client);
    }
keyboard:
    logf("[controle] Usando o modo TECLADO (reserva). Mapeamento:\n");
    for (const auto& r : KEY_RULES) logf("           %s\n", r.desc);
}

void InputInjector::apply(const GamepadState& s) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (s == last_) return;
    last_ = s;
    if (pad_) {
        XUSB_REPORT report;
        XUSB_REPORT_INIT(&report);
        report.wButtons = s.buttons;
        report.bLeftTrigger = s.leftTrigger;
        report.bRightTrigger = s.rightTrigger;
        report.sThumbLX = s.lx;
        report.sThumbLY = s.ly;
        report.sThumbRX = s.rx;
        report.sThumbRY = s.ry;
        vigem_target_x360_update((PVIGEM_CLIENT)client_, (PVIGEM_TARGET)pad_, report);
    } else {
        applyKeyboard(s);
    }
}

void InputInjector::applyKeyboard(const GamepadState& s) {
    INPUT inputs[KEY_RULE_COUNT];
    int n = 0;
    for (int i = 0; i < KEY_RULE_COUNT; i++) {
        bool want = KEY_RULES[i].active(s);
        bool has = (keysDown_ >> i) & 1u;
        if (want == has) continue;
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = KEY_RULES[i].scan;
        in.ki.dwFlags = KEYEVENTF_SCANCODE | (KEY_RULES[i].extended ? KEYEVENTF_EXTENDEDKEY : 0) |
                        (want ? 0 : KEYEVENTF_KEYUP);
        inputs[n++] = in;
        if (want) keysDown_ |= (1u << i);
        else keysDown_ &= ~(1u << i);
    }
    if (n > 0) SendInput(n, inputs, sizeof(INPUT));
}

void InputInjector::reset() {
    GamepadState neutral;
    apply(neutral);
    std::lock_guard<std::mutex> lock(mutex_);
    releaseMouseKeyboard();
}

// ---------------------------------------------------------------------------
// Mouse e teclado vindos do celular
// ---------------------------------------------------------------------------
void InputInjector::setScreenRect(int left, int top, int width, int height) {
    std::lock_guard<std::mutex> lock(mutex_);
    scrLeft_ = left;
    scrTop_ = top;
    scrW_ = width > 0 ? width : 1;
    scrH_ = height > 0 ? height : 1;
}

void InputInjector::mouse(uint8_t buttons, int dx, int dy, int wheel, int hwheel, bool absolute, uint16_t ax,
                          uint16_t ay) {
    std::lock_guard<std::mutex> lock(mutex_);
    INPUT in[8] = {};
    int n = 0;
    if (absolute) {
        // Posição na tela transmitida -> coordenada "normalizada" da área de trabalho inteira (todos os monitores).
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (vw < 2) vw = 2;
        if (vh < 2) vh = 2;
        double px = scrLeft_ + ax * (scrW_ - 1) / 65535.0;
        double py = scrTop_ + ay * (scrH_ - 1) / 65535.0;
        INPUT& m = in[n++];
        m.type = INPUT_MOUSE;
        m.mi.dx = (LONG)((px - vx) * 65535.0 / (vw - 1) + 0.5);
        m.mi.dy = (LONG)((py - vy) * 65535.0 / (vh - 1) + 0.5);
        m.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    } else if (dx || dy) {
        INPUT& m = in[n++];
        m.type = INPUT_MOUSE;
        m.mi.dx = dx;
        m.mi.dy = dy;
        m.mi.dwFlags = MOUSEEVENTF_MOVE;
    }
    static const DWORD downFlag[3] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN};
    static const DWORD upFlag[3] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP};
    for (int b = 0; b < 3; b++) {
        bool want = (buttons >> b) & 1, has = (mouseButtons_ >> b) & 1;
        if (want == has) continue;
        INPUT& m = in[n++];
        m.type = INPUT_MOUSE;
        m.mi.dwFlags = want ? downFlag[b] : upFlag[b];
    }
    mouseButtons_ = buttons & 7;
    if (wheel) {
        INPUT& m = in[n++];
        m.type = INPUT_MOUSE;
        m.mi.dwFlags = MOUSEEVENTF_WHEEL;
        m.mi.mouseData = (DWORD)wheel;
    }
    if (hwheel) {
        INPUT& m = in[n++];
        m.type = INPUT_MOUSE;
        m.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        m.mi.mouseData = (DWORD)hwheel;
    }
    if (n > 0) SendInput(n, in, sizeof(INPUT));
}

static bool isExtendedVk(uint16_t vk) {
    switch (vk) {
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
        case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        case VK_INSERT: case VK_DELETE: case VK_RCONTROL: case VK_RMENU:
        case VK_LWIN: case VK_RWIN: case VK_APPS: case VK_DIVIDE: case VK_NUMLOCK: case VK_SNAPSHOT:
            return true;
        default:
            return false;
    }
}

// Manda a tecla pelo código físico (scan code): funciona em campos de texto e também nos jogos.
void InputInjector::sendVk(uint16_t vk, bool down) {
    vk &= 0xFF;
    if (vk == 0) return;
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    DWORD flags = (down ? 0 : KEYEVENTF_KEYUP) | (isExtendedVk(vk) ? KEYEVENTF_EXTENDEDKEY : 0);
    if (scan) {
        in.ki.wScan = (WORD)scan;
        in.ki.wVk = vk;  // os dois: o Windows usa o scan code, e quem lê o código virtual também acha
        flags |= KEYEVENTF_SCANCODE;
    } else {
        in.ki.wVk = vk;
    }
    in.ki.dwFlags = flags;
    SendInput(1, &in, sizeof(INPUT));
    heldVk_[vk] = down;
}

void InputInjector::key(uint8_t kind, uint16_t code) {
    std::lock_guard<std::mutex> lock(mutex_);
    switch (kind) {
        case 0: sendVk(code, true); break;
        case 1: sendVk(code, false); break;
        case 3: sendVk(code, true); sendVk(code, false); break;
        case 2: {
            // Letra que existe no teclado do PC: aperta a tecla de verdade (com Shift se precisar).
            // Assim funciona em jogos e em atalhos (Ctrl+C). Acentos e emojis vão como texto Unicode.
            SHORT r = VkKeyScanW((WCHAR)code);
            bool simple = r != -1 && ((r >> 8) & 6) == 0;  // sem Ctrl/Alt (AltGr) no meio
            if (simple && code >= 0x20) {
                uint16_t vk = r & 0xFF;
                bool needShift = (r >> 8) & 1;
                bool shiftHeld = heldVk_[VK_SHIFT] || heldVk_[VK_LSHIFT] || heldVk_[VK_RSHIFT];
                bool addShift = needShift && !shiftHeld;
                if (addShift) sendVk(VK_LSHIFT, true);
                sendVk(vk, true);
                sendVk(vk, false);
                if (addShift) sendVk(VK_LSHIFT, false);
            } else if (code == '\r' || code == '\n') {
                sendVk(VK_RETURN, true);
                sendVk(VK_RETURN, false);
            } else {
                INPUT in[2] = {};
                for (int i = 0; i < 2; i++) {
                    in[i].type = INPUT_KEYBOARD;
                    in[i].ki.wScan = code;
                    in[i].ki.dwFlags = KEYEVENTF_UNICODE | (i ? KEYEVENTF_KEYUP : 0);
                }
                SendInput(2, in, sizeof(INPUT));
            }
            break;
        }
        default: break;
    }
}

void InputInjector::releaseMouseKeyboard() {
    for (int vk = 1; vk < 256; vk++)
        if (heldVk_[vk]) sendVk((uint16_t)vk, false);
    if (mouseButtons_) {
        INPUT in[3] = {};
        int n = 0;
        if (mouseButtons_ & 1) { in[n].type = INPUT_MOUSE; in[n++].mi.dwFlags = MOUSEEVENTF_LEFTUP; }
        if (mouseButtons_ & 2) { in[n].type = INPUT_MOUSE; in[n++].mi.dwFlags = MOUSEEVENTF_RIGHTUP; }
        if (mouseButtons_ & 4) { in[n].type = INPUT_MOUSE; in[n++].mi.dwFlags = MOUSEEVENTF_MIDDLEUP; }
        SendInput(n, in, sizeof(INPUT));
        mouseButtons_ = 0;
    }
}

}  // namespace bg
