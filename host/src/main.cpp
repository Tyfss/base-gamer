// Base Gamer 1.0 — programa do PC (janela, bandeja, QR code e configurações)
//
// Linha de comando (opcional; sobrepõe as configurações só nesta execução):
//   BaseGamerHost.exe [--tray] [--monitor N] [--fps N] [--bitrate MBPS] [--codec auto|h264|hevc]

#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <timeapi.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "engine.h"
#include "log.h"
#include "net.h"
#include "qrcodegen.hpp"
#include "remote.h"
#include "virtual_display.h"
#include "wake_status.h"
#include <memory>
#include "library.h"
#include "audio_route.h"
#include "theme.h"
#include <map>
#include <commdlg.h>

using namespace bg;

// ---------------------------------------------------------------------------
// Estado global da janela
// ---------------------------------------------------------------------------
static Config g_cfg;
static HostStatus g_status;
static std::thread g_engine;
static std::atomic<bool> g_stop{false};

static HWND g_wnd = nullptr;
static HWND g_lblStatus, g_lblDetail, g_lblPair, g_cmbMonitor, g_cmbFps, g_cmbBitrate, g_cmbCodec, g_cmbEncoder;
static HWND g_chkAutostart, g_chkMinimized, g_btnApply, g_editLog, g_chkPhoneAudio, g_cmbSilent, g_chkVirtual;
static std::vector<std::wstring> g_silentIds;
static HWND g_listDevices, g_btnRemove, g_btnNewKey, g_lblRemote, g_btnRetest, g_btnLibrary, g_chkRemote;
static HWND g_lblWake, g_btnWakePrepare, g_lblBios;
static WakeStatus g_wake;
static std::atomic<bool> g_wakeBusy{false};
static HWND g_libWnd, g_libList;
static std::vector<std::string> g_libIds;
static unsigned g_libShown = ~0u;
static unsigned g_remoteShown = 0;
static std::string g_qrPub;
static unsigned g_devicesShown = 0;
static std::vector<Device> g_devices;
static HFONT g_font, g_fontBold, g_fontMono, g_fontPixel, g_fontPixelSmall, g_fontLogo, g_fontNote;
static std::map<HWND, COLORREF> g_textColor;  // cor de cada texto fixo (o resto é branco)
static NOTIFYICONDATAW g_tray = {};
static qrcodegen::QrCode* g_qr = nullptr;
static unsigned g_logVersionShown = 0;
static size_t g_monitorsShown = 0;
static bool g_trayHintShown = false;
static float g_scale = 1.f;
// Abas: a maioria só precisa da primeira (conectar o celular); o resto fica para quem quiser mexer.
enum { TAB_HOME, TAB_SETTINGS, TAB_PHONES, TAB_REMOTE, TAB_WAKE, TAB_LOG, TAB_COUNT };
static const wchar_t* TAB_NAMES[TAB_COUNT] = {L"INICIO", L"CONFIGURAR", L"CELULARES", L"FORA DE CASA", L"LIGAR O PC",
                                              L"DETALHES"};
static int g_tab = TAB_HOME;
static int g_restarts = 0;  // quantas vezes o programa já se reabriu sozinho depois de travar
static int g_buildTab = -1;  // aba dos controles sendo criados (-1 = sempre visível)
static std::vector<std::pair<HWND, int>> g_tabCtl;
static HWND g_tabBtn[TAB_COUNT];

enum : int {
    ID_MONITOR = 101, ID_FPS, ID_BITRATE, ID_CODEC, ID_ENCODER, ID_AUTOSTART, ID_MINIMIZED, ID_APPLY, ID_LOG,
    ID_DEVICES, ID_REMOVE, ID_NEWKEY, ID_RETEST, ID_LIBRARY, ID_SHOWQR,
    ID_LIB_LIST, ID_LIB_ADD, ID_LIB_REMOVE, ID_LIB_RESCAN, ID_LIB_UNHIDE,
    ID_TAB0 = 150, ID_REMOTE = 170, ID_WAKE_PREPARE = 171,
    ID_TRAY_OPEN = 201, ID_TRAY_EXIT,
};
constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT WM_WAKE_STATUS = WM_APP + 2;  // terminou de ler a situação do "ligar pelo celular"
constexpr UINT_PTR TIMER_UI = 1;
constexpr UINT_PTR TIMER_QR = 2;
// O QR code leva a chave de pareamento: fica escondido e aparece só quando pedido (some sozinho em 2 min).
static bool g_qrVisible = false;
static HWND g_btnShowQr;

static const int FPS_VALUES[] = {60, 120};
static const int BITRATE_VALUES[] = {10, 20, 30, 50};
static const char* CODEC_VALUES[] = {"auto", "hevc", "h264"};
static const char* ENCODER_VALUES[] = {"auto", "amf", "mf", "software"};

static int S(int v) { return (int)(v * g_scale + 0.5f); }

static std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

// ---------------------------------------------------------------------------
// Motor (thread de streaming)
// ---------------------------------------------------------------------------
static void stopEngine() {
    g_stop = true;
    if (g_engine.joinable()) g_engine.join();
}

static void startEngine() {
    stopEngine();
    g_stop = false;
    Config copy = g_cfg;
    g_engine = std::thread([copy] { runEngine(copy, g_stop, g_status); });
}

// ---------------------------------------------------------------------------
// QR code: "basegamer://pc?v=1&id=..&name=..&port=..&ips=a,b"
// ---------------------------------------------------------------------------
static std::string urlEncode(const std::string& s) {
    std::string out;
    char hex[4];
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.') out += (char)c;
        else { std::snprintf(hex, sizeof(hex), "%%%02X", c); out += hex; }
    }
    return out;
}

static std::vector<std::string> pairIps() {
    std::vector<std::string> ips;
    for (auto& a : UdpServer::localAddresses()) {
        std::string ip = a.substr(0, a.find(' '));
        if (ip.rfind("192.168.56.", 0) == 0) continue;  // VirtualBox
        if (ip.rfind("169.254.", 0) == 0) continue;     // sem rede
        ips.push_back(ip);
    }
    return ips;
}

static void buildQr() {
    std::string ips;
    for (auto& ip : pairIps()) ips += (ips.empty() ? "" : ",") + ip;
    std::string url = "basegamer://pc?v=1&id=" + g_cfg.hostId + "&name=" + urlEncode(g_cfg.hostName) +
                      "&port=" + std::to_string(g_cfg.port) + "&ips=" + ips + "&key=" + g_cfg.pairKey;
    g_qrPub = remotePublicAddr();
    if (!g_qrPub.empty()) url += "&pub=" + g_qrPub;  // endereço para jogar fora de casa
    delete g_qr;
    g_qr = new qrcodegen::QrCode(qrcodegen::QrCode::encodeText(url.c_str(), qrcodegen::QrCode::Ecc::MEDIUM));

    std::wstring txt = L"PC: " + widen(g_cfg.hostName) + L"\nIP: " + widen(ips.empty() ? "-" : ips) +
                       L"\nCelular: ADICIONAR PC → leia o QR";
    SetWindowTextW(g_lblPair, txt.c_str());
}

// Área do QR code (coordenadas sem escala): 240 x 240 em (40, 78).
constexpr int QR_X = 40, QR_Y = 192, QR_BOX = 240;

static void paintQr(HDC dc) {
    if (!g_qr) return;
    int box = S(QR_BOX), x0 = S(QR_X), y0 = S(QR_Y);
    RECT bg = {x0, y0, x0 + box, y0 + box};
    if (!g_qrVisible) {
        // Escondido: moldura com grade, como a tela do fliperama.
        HBRUSH panel = CreateSolidBrush(ui::PANEL);
        FillRect(dc, &bg, panel);
        DeleteObject(panel);
        HPEN pen = CreatePen(PS_SOLID, 1, ui::GRID);
        HGDIOBJ old = SelectObject(dc, pen);
        for (int i = 1; i < 8; i++) {
            MoveToEx(dc, x0 + box * i / 8, y0, nullptr); LineTo(dc, x0 + box * i / 8, y0 + box);
            MoveToEx(dc, x0, y0 + box * i / 8, nullptr); LineTo(dc, x0 + box, y0 + box * i / 8);
        }
        SelectObject(dc, old);
        DeleteObject(pen);
        ui::panel(dc, x0, y0, box, box, nullptr, ui::CYAN, g_fontPixelSmall);
        return;
    }
    FillRect(dc, &bg, (HBRUSH)GetStockObject(WHITE_BRUSH));
    int n = g_qr->getSize();
    int module = box / (n + 8);
    int off = (box - module * n) / 2;
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            if (g_qr->getModule(x, y)) {
                RECT r = {x0 + off + x * module, y0 + off + y * module, x0 + off + (x + 1) * module,
                          y0 + off + (y + 1) * module};
                FillRect(dc, &r, black);
            }
    RECT outer = {x0 - S(4), y0 - S(4), x0 + box + S(4), y0 + box + S(4)};
    ui::panel(dc, outer.left, outer.top, outer.right - outer.left, outer.bottom - outer.top, nullptr, ui::CYAN,
              g_fontPixelSmall);
}

// Fundo da janela: logotipo e molduras (no lugar das caixas cinza do Windows).
static void paintChrome(HDC dc) {
    ui::shadowText(dc, S(28), S(18), L"BASE GAMER", g_fontLogo, ui::YELLOW, ui::PINK, S(3));
    HGDIOBJ old = SelectObject(dc, g_fontPixelSmall);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ui::PINK);
    const wchar_t* sub = L"- PLAYER 1 · PC -";
    SIZE sz{};
    GetTextExtentPoint32W(dc, sub, (int)wcslen(sub), &sz);
    TextOutW(dc, S(160) - sz.cx / 2, S(52), sub, (int)wcslen(sub));
    SelectObject(dc, old);
    switch (g_tab) {
        case TAB_HOME: ui::panel(dc, S(310), S(178), S(490), S(330), L"COMO JOGAR", ui::CYAN, g_fontPixelSmall); break;
        case TAB_SETTINGS: ui::panel(dc, S(20), S(178), S(780), S(330), L"AJUSTES", ui::CYAN, g_fontPixelSmall); break;
        case TAB_PHONES: ui::panel(dc, S(20), S(178), S(780), S(200), L"CELULARES AUTORIZADOS", ui::CYAN, g_fontPixelSmall); break;
        case TAB_REMOTE: ui::panel(dc, S(20), S(178), S(780), S(150), L"JOGAR FORA DE CASA", ui::CYAN, g_fontPixelSmall); break;
        case TAB_WAKE: ui::panel(dc, S(20), S(178), S(780), S(330), L"LIGAR O PC PELO CELULAR", ui::CYAN, g_fontPixelSmall); break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// Bandeja (ícone ao lado do relógio)
// ---------------------------------------------------------------------------
static void trayAdd(HWND w) {
    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = w;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_tray.uCallbackMessage = WM_TRAY;
    g_tray.hIcon = LoadIcon(GetModuleHandleW(nullptr), MAKEINTRESOURCE(1));
    wcscpy(g_tray.szTip, L"Base Gamer");
    Shell_NotifyIconW(NIM_ADD, &g_tray);
    g_tray.uVersion = NOTIFYICON_VERSION_4;  // avisos no formato atual do Windows 10/11
    Shell_NotifyIconW(NIM_SETVERSION, &g_tray);
}

// Ícone perto do relógio muda enquanto um celular está conectado (sempre visível, mesmo com "Não incomodar").
static void trayConnectedIcon(bool connected) {
    g_tray.uFlags = NIF_ICON;
    g_tray.hIcon = LoadIcon(GetModuleHandleW(nullptr), MAKEINTRESOURCE(connected ? 2 : 1));
    Shell_NotifyIconW(NIM_MODIFY, &g_tray);
}

static void trayTip(const std::wstring& tip) {
    wcsncpy(g_tray.szTip, tip.c_str(), 127);
    g_tray.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_tray);
}

static bool trayBalloon(const wchar_t* title, const wchar_t* text) {
    g_tray.uFlags = NIF_INFO;
    wcsncpy(g_tray.szInfoTitle, title, 63);
    g_tray.szInfoTitle[63] = 0;
    wcsncpy(g_tray.szInfo, text, 255);
    g_tray.szInfo[255] = 0;
    g_tray.dwInfoFlags = NIIF_INFO;
    return Shell_NotifyIconW(NIM_MODIFY, &g_tray) != FALSE;
}

static void showWindow() {
    ShowWindow(g_wnd, SW_SHOW);
    ShowWindow(g_wnd, SW_RESTORE);
    SetForegroundWindow(g_wnd);
}

// ---------------------------------------------------------------------------
// Controles
// ---------------------------------------------------------------------------
static HWND mk(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, HFONT f) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), g_wnd,
                             (HMENU)(INT_PTR)id, GetModuleHandle(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
    if (g_buildTab >= 0) g_tabCtl.push_back({c, g_buildTab});
    return c;
}

static void showTab(int t) {
    g_tab = t;
    for (auto& [c, tab] : g_tabCtl) {
        bool on = tab == t;
        if (c == g_btnShowQr) on = on && !g_qrVisible;
        ShowWindow(c, on ? SW_SHOW : SW_HIDE);
    }
    for (int i = 0; i < TAB_COUNT; i++) {
        ui::setAccent(g_tabBtn[i], i == t ? ui::YELLOW : ui::DIM);
        InvalidateRect(g_tabBtn[i], nullptr, TRUE);
    }
    InvalidateRect(g_wnd, nullptr, TRUE);
}

static void comboAdd(HWND c, const wchar_t* t) { SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)t); }
static int comboSel(HWND c) { return (int)SendMessageW(c, CB_GETCURSEL, 0, 0); }
static void comboSet(HWND c, int i) { SendMessageW(c, CB_SETCURSEL, i, 0); }

static void createControls() {
    g_font = ui::textFont(S(21));
    g_fontBold = ui::textFont(S(28));
    g_fontNote = ui::textFont(S(18));
    g_fontMono = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Consolas");
    g_fontPixel = ui::pixelFont(S(9));
    g_fontPixelSmall = ui::pixelFont(S(8));
    g_fontLogo = ui::pixelFont(S(22));
    auto button = [](const wchar_t* t, int x, int y, int w, int h, int id, COLORREF accent) {
        HWND b = mk(L"BUTTON", t, BS_OWNERDRAW | WS_TABSTOP, x, y, w, h, id, g_fontPixel);
        ui::setAccent(b, accent);
        return b;
    };
    auto check = [](const wchar_t* t, int x, int y, int w, int id) {
        HWND b = mk(L"BUTTON", t, BS_OWNERDRAW | WS_TABSTOP, x, y, w, 24, id, g_font);
        ui::makeCheck(b, false);
        return b;
    };
    auto label = [](const wchar_t* t, int x, int y, int w, int h, HFONT f, COLORREF c) {
        HWND l = mk(L"STATIC", t, 0, x, y, w, h, 0, f);
        g_textColor[l] = c;
        return l;
    };
    auto combo = [](int x, int y, int w, int id) {
        HWND c = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x, y, w, 240, id, g_font);
        ui::darkControl(c, true);
        return c;
    };

    // Sempre visível: logotipo (desenhado), situação e biblioteca.
    g_lblStatus = label(L"Iniciando...", 330, 18, 290, 32, g_fontBold, ui::YELLOW);
    g_btnLibrary = button(L"BIBLIOTECA", 625, 18, 175, 34, ID_LIBRARY, ui::YELLOW);
    g_lblDetail = label(L"", 330, 56, 470, 60, g_font, ui::DIM);
    static const int tabW[TAB_COUNT] = {100, 145, 125, 145, 135, 105};
    for (int i = 0, x = 20; i < TAB_COUNT; x += tabW[i] + 5, i++)
        g_tabBtn[i] = button(TAB_NAMES[i], x, 126, tabW[i], 34, ID_TAB0 + i, i == 0 ? ui::YELLOW : ui::DIM);

    // ---- INÍCIO: o que quase todo mundo precisa ----
    g_buildTab = TAB_HOME;
    g_lblPair = label(L"", 24, 444, 280, 66, g_fontNote, ui::WHITE);
    g_btnShowQr = button(L"MOSTRAR QR", QR_X + 40, QR_Y + 103, QR_BOX - 80, 34, ID_SHOWQR, ui::CYAN);
    label(L"1. Instale o app Base Gamer no celular.\n\n"
          L"2. No app, toque em ADICIONAR PC e leia o QR code (clique em MOSTRAR QR).\n\n"
          L"3. Toque no nome do PC no celular para jogar — em casa ou fora dela.\n\n"
          L"Ligar e desligar o PC pelo celular: aba LIGAR O PC.\n"
          L"Dúvidas (internet travando, tela preta)? No app: AJUDA E DICAS.",
          330, 200, 455, 290, g_font, ui::WHITE);

    // ---- CONFIGURAR ----
    g_buildTab = TAB_SETTINGS;
    const int lx = 40, cx = 230, cw = 330;
    label(L"Monitor:", lx, 196, 180, 24, g_font, ui::WHITE);
    g_cmbMonitor = combo(cx, 192, cw, ID_MONITOR);
    label(L"Quadros/s:", lx, 228, 180, 24, g_font, ui::WHITE);
    g_cmbFps = combo(cx, 224, cw, ID_FPS);
    comboAdd(g_cmbFps, L"60 fps");
    comboAdd(g_cmbFps, L"120 fps (recomendado)");
    label(L"Qualidade máxima:", lx, 260, 180, 24, g_font, ui::WHITE);
    g_cmbBitrate = combo(cx, 256, cw, ID_BITRATE);
    comboAdd(g_cmbBitrate, L"10 Mbps (economia / fora de casa)");
    comboAdd(g_cmbBitrate, L"20 Mbps");
    comboAdd(g_cmbBitrate, L"30 Mbps (recomendado)");
    comboAdd(g_cmbBitrate, L"50 Mbps (máxima)");
    label(L"Vídeo / encoder:", lx, 292, 180, 24, g_font, ui::WHITE);
    g_cmbCodec = combo(cx, 288, 160, ID_CODEC);
    comboAdd(g_cmbCodec, L"Auto (HEVC)");
    comboAdd(g_cmbCodec, L"Sempre HEVC");
    comboAdd(g_cmbCodec, L"Sempre H.264");
    g_cmbEncoder = combo(cx + 165, 288, cw - 165, ID_ENCODER);
    comboAdd(g_cmbEncoder, L"Automático");
    comboAdd(g_cmbEncoder, L"AMD AMF");
    comboAdd(g_cmbEncoder, L"Placa (Windows)");
    comboAdd(g_cmbEncoder, L"Processador");
    label(L"Saída silenciosa:", lx, 324, 180, 24, g_font, ui::WHITE);
    g_cmbSilent = combo(cx, 320, cw, 0);
    g_chkPhoneAudio = check(L"Som só no celular (o PC fica mudo enquanto joga)", lx, 358, 520, 0);
    g_chkVirtual = check(L"Tela virtual sempre ligada (jogos que bloqueiam captura)", lx, 386, 560, 0);
    g_chkAutostart = check(L"Iniciar junto com o Windows", lx, 414, 400, ID_AUTOSTART);
    g_chkMinimized = check(L"Abrir escondido (perto do relógio)", lx, 442, 400, ID_MINIMIZED);
    g_btnApply = button(L"APLICAR", 660, 460, 125, 34, ID_APPLY, ui::GREEN);

    // ---- CELULARES ----
    g_buildTab = TAB_PHONES;
    g_listDevices = mk(L"LISTBOX", L"", WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 36, 200, 495, 160,
                       ID_DEVICES, g_font);
    ui::darkControl(g_listDevices, false);
    g_btnRemove = button(L"REMOVER CELULAR", 550, 200, 235, 34, ID_REMOVE, ui::RED);
    g_btnNewKey = button(L"NOVO QR CODE", 550, 242, 235, 34, ID_NEWKEY, ui::CYAN);
    label(L"(o QR antigo deixa de funcionar)", 552, 280, 240, 20, g_fontNote, ui::DIM);

    // ---- FORA DE CASA ----
    g_buildTab = TAB_REMOTE;
    g_lblRemote = label(L"Testando a internet da casa...", 36, 200, 590, 115, g_font, ui::WHITE);
    g_btnRetest = button(L"TESTAR DE NOVO", 640, 204, 145, 34, ID_RETEST, ui::CYAN);
    g_chkRemote = check(L"Permitir jogar fora de casa", 36, 340, 400, ID_REMOTE);
    label(L"Para o celular achar o PC pela internet, o Base Gamer usa o ntfy.sh (recados cifrados) e servidores "
          L"STUN do Google e da Cloudflare. O jogo em si vai direto do PC para o celular, cifrado.",
          36, 368, 750, 60, g_fontNote, ui::DIM);

    // ---- LIGAR O PC ----
    g_buildTab = TAB_WAKE;
    g_lblWake = label(L"Verificando...", 36, 198, 560, 128, g_font, ui::WHITE);
    g_btnWakePrepare = button(L"PREPARAR O WINDOWS", 600, 200, 185, 34, ID_WAKE_PREPARE, ui::GREEN);
    label(L"(pede permissão; a internet\ncai por alguns segundos)", 602, 238, 190, 40, g_fontNote, ui::DIM);
    g_lblBios = label(L"", 36, 332, 750, 170, g_font, ui::YELLOW);

    // ---- DETALHES ----
    g_buildTab = TAB_LOG;
    label(L"Registro (também salvo em %APPDATA%\\BaseGamer\\log.txt):", 20, 176, 600, 22, g_fontNote, ui::DIM);
    g_editLog = mk(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 20, 200, 780, 308, ID_LOG,
                   g_fontMono);
    ui::darkControl(g_editLog, false);
    g_buildTab = -1;

    // Valores atuais
    for (int i = 0; i < 2; i++) if (FPS_VALUES[i] == g_cfg.fps) comboSet(g_cmbFps, i);
    if (comboSel(g_cmbFps) < 0) comboSet(g_cmbFps, 1);
    int bi = 2;
    for (int i = 0; i < 4; i++) if (BITRATE_VALUES[i] == g_cfg.bitrateMbps) bi = i;
    comboSet(g_cmbBitrate, bi);
    int ci = 0;
    for (int i = 0; i < 3; i++) if (g_cfg.codec == CODEC_VALUES[i]) ci = i;
    comboSet(g_cmbCodec, ci);
    int ei = 0;
    for (int i = 0; i < 4; i++) if (g_cfg.encoder == ENCODER_VALUES[i]) ei = i;
    comboSet(g_cmbEncoder, ei);
    ui::setCheck(g_chkAutostart, isAutostartEnabled());
    ui::setCheck(g_chkMinimized, g_cfg.startMinimized);
    ui::setCheck(g_chkPhoneAudio, g_cfg.phoneOnlyAudio);
    ui::setCheck(g_chkVirtual, g_cfg.virtualAlways);
    ui::setCheck(g_chkRemote, g_cfg.remoteEnabled);

    // Saídas de som: "Automático" + as do PC. A automática é a do monitor (HDMI/DisplayPort) ou a da Steam.
    std::wstring chosen(g_cfg.silentDevice.begin(), g_cfg.silentDevice.end());
    std::wstring autoDev = pickSilentDevice(L"");
    std::wstring autoName = L"nenhuma encontrada";
    auto devs = listOutputDevices();
    for (auto& d : devs) if (d.id == autoDev) autoName = d.name;
    comboAdd(g_cmbSilent, (L"Automático (" + autoName + L")").c_str());
    g_silentIds.assign(1, L"");
    int si = 0;
    for (auto& d : devs) {
        comboAdd(g_cmbSilent, (d.name + (d.isDefault ? L"  [saída atual]" : L"")).c_str());
        g_silentIds.push_back(d.id);
        if (d.id == chosen) si = (int)g_silentIds.size() - 1;
    }
    comboSet(g_cmbSilent, si);
}

static void applySettings() {
    int i = comboSel(g_cmbMonitor);
    g_cfg.monitor = i <= 0 ? -1 : i - 1;
    i = comboSel(g_cmbFps);
    if (i >= 0) g_cfg.fps = FPS_VALUES[i];
    i = comboSel(g_cmbBitrate);
    if (i >= 0) g_cfg.bitrateMbps = BITRATE_VALUES[i];
    i = comboSel(g_cmbCodec);
    if (i >= 0) g_cfg.codec = CODEC_VALUES[i];
    i = comboSel(g_cmbEncoder);
    if (i >= 0) g_cfg.encoder = ENCODER_VALUES[i];
    g_cfg.startMinimized = ui::getCheck(g_chkMinimized);
    g_cfg.phoneOnlyAudio = ui::getCheck(g_chkPhoneAudio);
    g_cfg.virtualAlways = ui::getCheck(g_chkVirtual);
    setVirtualDisplayAlways(g_cfg.virtualAlways);
    i = comboSel(g_cmbSilent);
    if (i >= 0 && i < (int)g_silentIds.size()) {
        std::string id;
        for (wchar_t c : g_silentIds[i]) id += (char)c;  // ids de dispositivo são só ASCII
        g_cfg.silentDevice = id;
    }
    saveConfig(g_cfg);
    setAutostart(ui::getCheck(g_chkAutostart));
    logf("[config] Aplicando: monitor %d, %d fps, ate %d Mbps, formato %s\n", g_cfg.monitor, g_cfg.fps,
         g_cfg.bitrateMbps, g_cfg.codec.c_str());
    SetWindowTextW(g_lblStatus, L"Reiniciando...");
    startEngine();
}

static void refreshDevices() {
    g_devices = loadDevices();
    SendMessageW(g_listDevices, LB_RESETCONTENT, 0, 0);
    if (g_devices.empty())
        SendMessageW(g_listDevices, LB_ADDSTRING, 0, (LPARAM)L"Nenhum ainda. Leia o QR code com o app Base Gamer.");
    for (auto& d : g_devices) SendMessageW(g_listDevices, LB_ADDSTRING, 0, (LPARAM)widen(d.name + "   (" + d.id.substr(0, 6) + ")").c_str());
    EnableWindow(g_btnRemove, !g_devices.empty());
}

static void removeSelectedDevice() {
    int i = (int)SendMessageW(g_listDevices, LB_GETCURSEL, 0, 0);
    if (i < 0 || i >= (int)g_devices.size()) {
        MessageBoxW(g_wnd, L"Selecione um celular na lista primeiro.", L"Base Gamer", MB_OK | MB_ICONINFORMATION);
        return;
    }
    Device d = g_devices[i];
    std::wstring q = L"Remover \"" + widen(d.name) + L"\"?\n\nEle será desconectado e só volta lendo o QR code de novo.";
    if (MessageBoxW(g_wnd, q.c_str(), L"Base Gamer", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    removeDevice(d.id);
    logf("[seguranca] Celular removido: %s\n", d.name.c_str());
    startEngine();  // reinicia a rede: derruba a sessão desse celular se estiver conectado
}

static void setQrVisible(bool on) {
    g_qrVisible = on;
    ShowWindow(g_btnShowQr, on || g_tab != TAB_HOME ? SW_HIDE : SW_SHOW);
    if (on) SetTimer(g_wnd, TIMER_QR, 120000, nullptr);
    else KillTimer(g_wnd, TIMER_QR);
    InvalidateRect(g_wnd, nullptr, TRUE);
}

static void regeneratePairKey() {
    if (MessageBoxW(g_wnd,
                    L"Gerar um novo QR code?\n\nOs celulares já autorizados continuam funcionando, "
                    L"mas o QR code antigo (ex.: uma foto dele) deixa de servir para adicionar celulares.",
                    L"Base Gamer", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    g_cfg.pairKey = newPairKey();
    saveConfig(g_cfg);
    buildQr();
    setQrVisible(true);
    logf("[seguranca] Novo QR code gerado.\n");
    startEngine();
}

// ---------------------------------------------------------------------------
// Janela "Biblioteca de jogos": os jogos que o celular pode abrir.
// ---------------------------------------------------------------------------
static std::wstring wideUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

static void refreshLibraryList() {
    auto games = Library::get().games();
    g_libShown = Library::get().version();
    wchar_t title[64];
    swprintf(title, 64, L"BIBLIOTECA (%d)", (int)games.size());
    SetWindowTextW(g_btnLibrary, title);
    if (!g_libList) return;
    SendMessageW(g_libList, LB_RESETCONTENT, 0, 0);
    g_libIds.clear();
    for (auto& g : games) {
        std::wstring line = L"[" + wideUtf8(g.source) + L"]   " + wideUtf8(g.name);
        SendMessageW(g_libList, LB_ADDSTRING, 0, (LPARAM)line.c_str());
        g_libIds.push_back(g.id);
    }
    if (games.empty())
        SendMessageW(g_libList, LB_ADDSTRING, 0,
                     (LPARAM)L"Nenhum jogo encontrado. Use \"Adicionar jogo (.exe)\" para escolher um.");
}

static void libraryAddExe() {
    wchar_t file[MAX_PATH * 2] = {};
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof(of);
    of.hwndOwner = g_libWnd;
    of.lpstrFilter = L"Jogos (*.exe)\0*.exe\0Atalhos (*.lnk, *.url)\0*.lnk;*.url\0Todos os arquivos\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH * 2;
    of.lpstrTitle = L"Escolha o executável do jogo";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return;
    std::string name = Library::get().addExe(file);
    logf("[jogos] Adicionado: %s\n", name.c_str());
    refreshLibraryList();
}

static void libraryRemoveSelected() {
    int i = (int)SendMessageW(g_libList, LB_GETCURSEL, 0, 0);
    if (i < 0 || i >= (int)g_libIds.size()) {
        MessageBoxW(g_libWnd, L"Selecione um jogo na lista primeiro.", L"Base Gamer", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::string id = g_libIds[i];
    bool manual = id.rfind("exe:", 0) == 0;
    const wchar_t* q = manual ? L"Tirar este jogo da biblioteca?"
                              : L"Esconder este jogo da biblioteca?\n\n(Ele continua instalado; para mostrar de novo use "
                                L"\"Mostrar escondidos\".)";
    if (MessageBoxW(g_libWnd, q, L"Base Gamer", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    Library::get().remove(id);
    refreshLibraryList();
}

static LRESULT CALLBACK libWndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case ID_LIB_ADD: libraryAddExe(); break;
                case ID_LIB_REMOVE: libraryRemoveSelected(); break;
                case ID_LIB_RESCAN: Library::get().rescan(); refreshLibraryList(); break;
                case ID_LIB_UNHIDE: Library::get().unhideAll(); refreshLibraryList(); break;
            }
            return 0;
        case WM_DRAWITEM:
            if (ui::drawItem((const DRAWITEMSTRUCT*)lp)) return TRUE;
            break;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORLISTBOX:
            SetTextColor((HDC)wp, ui::WHITE);
            SetBkColor((HDC)wp, ui::BG);
            return (LRESULT)ui::bgBrush();
        case WM_CLOSE:
            ShowWindow(w, SW_HIDE);
            return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static void openLibraryWindow() {
    if (!g_libWnd) {
        HINSTANCE inst = GetModuleHandle(nullptr);
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = libWndProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = ui::bgBrush();
        wc.lpszClassName = L"BaseGamerLibrary";
        wc.hIcon = LoadIcon(inst, MAKEINTRESOURCE(1));
        RegisterClassExW(&wc);
        RECT r = {0, 0, S(640), S(470)};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW & ~(WS_MAXIMIZEBOX | WS_THICKFRAME), FALSE);
        g_libWnd = CreateWindowExW(0, L"BaseGamerLibrary", L"Base Gamer - Biblioteca de jogos",
                                   WS_OVERLAPPEDWINDOW & ~(WS_MAXIMIZEBOX | WS_THICKFRAME), CW_USEDEFAULT, CW_USEDEFAULT,
                                   r.right - r.left, r.bottom - r.top, g_wnd, nullptr, inst, nullptr);
        ui::darkTitleBar(g_libWnd);
        auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int cw, int ch, int id) {
            HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(cw), S(ch), g_libWnd,
                                     (HMENU)(INT_PTR)id, inst, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
            return c;
        };
        add(L"STATIC",
            L"Estes são os jogos que aparecem no celular. Os da Steam e da Epic entram sozinhos; "
            L"qualquer outro jogo você adiciona escolhendo o .exe dele.",
            0, 20, 15, 600, 40, 0);
        g_libList = add(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 20, 65, 600, 330,
                        ID_LIB_LIST);
        ui::darkControl(g_libList, false);
        auto btn = [&](const wchar_t* t, int x, int w, int id, COLORREF a) {
            HWND b = add(L"BUTTON", t, BS_OWNERDRAW | WS_TABSTOP, x, 410, w, 34, id);
            SendMessageW(b, WM_SETFONT, (WPARAM)g_fontPixelSmall, TRUE);
            ui::setAccent(b, a);
        };
        btn(L"+ ADICIONAR .EXE", 20, 170, ID_LIB_ADD, ui::GREEN);
        btn(L"REMOVER", 200, 140, ID_LIB_REMOVE, ui::RED);
        btn(L"PROCURAR", 350, 130, ID_LIB_RESCAN, ui::CYAN);
        btn(L"ESCONDIDOS", 490, 130, ID_LIB_UNHIDE, ui::YELLOW);
    }
    refreshLibraryList();
    ShowWindow(g_libWnd, SW_SHOW);
    SetForegroundWindow(g_libWnd);
}

// Lê (e, se pedido, prepara) a situação do "ligar o PC pelo celular" numa thread; a janela atualiza depois.
static void refreshWake(bool prepare) {
    if (g_wakeBusy.exchange(true)) return;
    if (prepare) SetWindowTextW(g_lblWake, L"Preparando a placa de rede... (aceite o pedido de permissão do Windows)");
    std::thread([prepare] {
        if (prepare) prepareWake();
        WakeStatus st = readWakeStatus();
        PostMessageW(g_wnd, WM_WAKE_STATUS, 0, (LPARAM)new WakeStatus(st));
    }).detach();
}

static void showWakeStatus() {
    std::wstring t = L"Suspenda o PC pelo celular (menu do jogo > SUSPENDER) e ligue de novo pelo botão ENERGIA do app.\n\n";
    if (g_wake.nic.empty())
        t += L"[!] Placa com cabo: nenhuma conectada. Pelo Wi-Fi do PC quase nunca dá para ligar.\n";
    else
        t += L"[OK] Placa com cabo: " + g_wake.nic + L"\n";
    if (!g_wake.nic.empty())
        t += g_wake.armed ? L"[OK] Windows: pronto.\n" : L"[!] Windows: falta preparar. Clique em PREPARAR O WINDOWS.\n";
    RemoteInfo ri = remoteInfo();
    if (!g_cfg.remoteEnabled)
        t += L"[-] Fora de casa: desligado (aba FORA DE CASA). Só na rede de casa.";
    else if (!ri.done)
        t += L"[-] Fora de casa: testando a internet...";
    else if (ri.ipv6.empty())
        t += L"[-] Fora de casa: esta internet não tem IPv6; só dá para ligar na rede de casa.";
    else if (ri.wakeIpv6)
        t += L"[OK] Fora de casa: pode funcionar pelo IPv6 (o roteador abriu o caminho). Teste pelos dados móveis.";
    else
        t += L"[-] Fora de casa: o roteador não abriu o caminho IPv6; só dá para ligar na rede de casa.";
    SetWindowTextW(g_lblWake, t.c_str());
    std::wstring b = L"FALTA 1 PASSO NA BIOS (só uma vez)";
    if (!g_wake.boardModel.empty()) b += L" · " + g_wake.boardMaker + L" " + g_wake.boardModel;
    b += L"\n" + biosGuide(g_wake.boardMaker) + L"\n(os nomes podem mudar um pouco conforme a versão da BIOS)";
    SetWindowTextW(g_lblBios, b.c_str());
}

static void setRemoteEnabled(bool on) {
    if (on == g_cfg.remoteEnabled) return;
    g_cfg.remoteEnabled = on;
    saveConfig(g_cfg);
    if (on) {
        SetWindowTextW(g_lblRemote, L"Testando a internet da casa...");
        startRemote((uint16_t)g_cfg.port);
    } else {
        stopRemote();
        SetWindowTextW(g_lblRemote, L"Jogar fora de casa está desligado. O Base Gamer só funciona na rede de casa.");
        logf("[fora de casa] Desligado nas configuracoes.\n");
    }
}

static void updateUi() {
    if (Library::get().version() != g_libShown) refreshLibraryList();
    if (remoteVersion() != g_remoteShown) {
        g_remoteShown = remoteVersion();
        RemoteInfo ri = remoteInfo();
        SetWindowTextW(g_lblRemote, widen(ri.summary).c_str());
        if (ri.publicAddr != g_qrPub) {  // o QR passa a levar (ou deixa de levar) o endereço de fora de casa
            buildQr();
            InvalidateRect(g_wnd, nullptr, TRUE);
        }
    }
    if (devicesVersion() != g_devicesShown) {
        g_devicesShown = devicesVersion();
        size_t before = g_devices.size();
        refreshDevices();
        if (g_devices.size() > before && g_qrVisible) setQrVisible(false);  // celular novo pareado: esconde
    }
    std::wstring status, detail, tip;
    std::vector<std::string> monitors;
    int inUse;
    {
        std::lock_guard<std::mutex> lock(g_status.mutex);
        if (!g_status.error.empty()) {
            status = L"> PROBLEMA";
            detail = widen(g_status.error);
        } else if (g_status.clientConnected) {
            status = L"> CELULAR CONECTADO";
            wchar_t d[300];
            swprintf(d, 300, L"%hs\n%.0f fps  ·  %.1f Mbps (alvo %.0f)  ·  %hs  ·  encode %.1f ms\n%hs",
                     g_status.clientName.c_str(), g_status.fps, g_status.mbps, g_status.bitrateTarget,
                     g_status.codec.c_str(), g_status.encodeMs, g_status.encoderName.c_str());
            detail = d;
        } else if (g_status.running) {
            status = L"> PRONTO PARA JOGAR";
            detail = L"Controles: " + widen(g_status.controlMode) + L"\nPlaca: " + widen(g_status.gpuName);
        } else {
            status = L"Iniciando...";
        }
        monitors = g_status.monitors;
        inUse = g_status.monitorInUse;
    }
    // Aviso perto do relógio quando um celular conecta (se não foi você, remova o celular na lista).
    static bool wasConnected = false;
    bool nowConnected = status == L"> CELULAR CONECTADO";
    if (nowConnected && !wasConnected) {
        std::string who;
        {
            std::lock_guard<std::mutex> lock(g_status.mutex);
            who = g_status.clientName;
        }
        bool shown = trayBalloon(L"Celular conectado ao Base Gamer", widen(who).c_str());
        logf("[seguranca] Celular conectado: %s (aviso do Windows %s)\n", who.c_str(),
             shown ? "enviado" : "recusado pelo Windows");
    }
    if (nowConnected != wasConnected) trayConnectedIcon(nowConnected);
    wasConnected = nowConnected;
    wchar_t cur[300];
    GetWindowTextW(g_lblStatus, cur, 300);
    if (status != cur) {
        g_textColor[g_lblStatus] = status == L"> CELULAR CONECTADO" ? ui::GREEN
                                   : status == L"> PROBLEMA"        ? ui::RED
                                                                    : ui::YELLOW;
        SetWindowTextW(g_lblStatus, status.c_str());
        trayTip(L"Base Gamer — " + status);
    }
    GetWindowTextW(g_lblDetail, cur, 300);
    if (detail != cur) SetWindowTextW(g_lblDetail, detail.c_str());

    // Lista de monitores (preenchida quando o motor descobre os monitores)
    if (!monitors.empty() && monitors.size() != g_monitorsShown) {
        g_monitorsShown = monitors.size();
        SendMessageW(g_cmbMonitor, CB_RESETCONTENT, 0, 0);
        comboAdd(g_cmbMonitor, L"Principal (automático)");
        for (auto& m : monitors) comboAdd(g_cmbMonitor, widen("Monitor " + m).c_str());
        comboSet(g_cmbMonitor, g_cfg.monitor < 0 ? 0 : g_cfg.monitor + 1);
        (void)inUse;
    }

    // Log
    unsigned v = logVersion();
    if (v != g_logVersionShown) {
        g_logVersionShown = v;
        std::string all;
        for (auto& l : logTail(200)) all += l + "\r\n";
        std::wstring w = widen(all);
        SetWindowTextW(g_editLog, w.c_str());
        SendMessageW(g_editLog, EM_LINESCROLL, 0, 100000);
    }
}

// ---------------------------------------------------------------------------
// Janela
// ---------------------------------------------------------------------------
static LRESULT CALLBACK wndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            g_wnd = w;
            ui::darkTitleBar(w);
            createControls();
            showTab(TAB_HOME);
            buildQr();
            trayAdd(w);
            SetTimer(w, TIMER_UI, 500, nullptr);
            setQrVisible(loadDevices().empty());  // primeira vez (nenhum celular): já mostra
            return 0;
        case WM_TIMER:
            if (wp == TIMER_UI) updateUi();
            if (wp == TIMER_QR) setQrVisible(false);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(w, &ps);
            paintChrome(dc);
            if (g_tab == TAB_HOME) paintQr(dc);
            EndPaint(w, &ps);
            return 0;
        }
        case WM_DRAWITEM:
            if (ui::drawItem((const DRAWITEMSTRUCT*)lp)) return TRUE;
            break;
        case WM_CTLCOLORSTATIC: {
            HDC dc = (HDC)wp;
            if ((HWND)lp == g_editLog) {
                SetTextColor(dc, ui::GREEN);
                SetBkColor(dc, ui::LOGBG);
                return (LRESULT)ui::logBrush();
            }
            auto it = g_textColor.find((HWND)lp);
            SetTextColor(dc, it != g_textColor.end() ? it->second : ui::WHITE);
            SetBkColor(dc, ui::BG);
            return (LRESULT)ui::bgBrush();
        }
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, ui::WHITE);
            SetBkColor(dc, ui::BG);
            return (LRESULT)ui::bgBrush();
        }
        case WM_COMMAND:
            if (HIWORD(wp) == BN_CLICKED && lp) ui::onClicked((HWND)lp);  // caixas de marcar
            if (LOWORD(wp) >= ID_TAB0 && LOWORD(wp) < ID_TAB0 + TAB_COUNT) {
                showTab(LOWORD(wp) - ID_TAB0);
                if (g_tab == TAB_WAKE) refreshWake(false);
            }
            else if (LOWORD(wp) == ID_SHOWQR) setQrVisible(true);
            else if (LOWORD(wp) == ID_REMOTE) setRemoteEnabled(ui::getCheck(g_chkRemote));
            else if (LOWORD(wp) == ID_WAKE_PREPARE) refreshWake(true);
            else if (LOWORD(wp) == ID_APPLY) applySettings();
            else if (LOWORD(wp) == ID_REMOVE) removeSelectedDevice();
            else if (LOWORD(wp) == ID_NEWKEY) regeneratePairKey();
            else if (LOWORD(wp) == ID_LIBRARY) openLibraryWindow();
            else if (LOWORD(wp) == ID_RETEST && g_cfg.remoteEnabled) {
                SetWindowTextW(g_lblRemote, L"Testando a internet da casa...");
                retestRemote();
            }
            else if (LOWORD(wp) == ID_TRAY_OPEN) showWindow();
            else if (LOWORD(wp) == ID_TRAY_EXIT) DestroyWindow(w);
            return 0;
        case WM_WAKE_STATUS: {
            std::unique_ptr<WakeStatus> st((WakeStatus*)lp);
            g_wake = *st;
            g_wakeBusy = false;
            showWakeStatus();
            return 0;
        }
        case WM_TRAY:
            if (LOWORD(lp) == WM_LBUTTONDBLCLK || LOWORD(lp) == WM_LBUTTONUP) showWindow();
            else if (LOWORD(lp) == WM_RBUTTONUP) {
                HMENU m = CreatePopupMenu();
                AppendMenuW(m, MF_STRING, ID_TRAY_OPEN, L"Abrir Base Gamer");
                AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(m, MF_STRING, ID_TRAY_EXIT, L"Sair (desliga o Base Gamer)");
                POINT p;
                GetCursorPos(&p);
                SetForegroundWindow(w);
                TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, w, nullptr);
                DestroyMenu(m);
            }
            return 0;
        case WM_CLOSE:
            // Fechar = esconder. O Base Gamer continua funcionando ao lado do relógio.
            ShowWindow(w, SW_HIDE);
            if (!g_trayHintShown) {
                g_trayHintShown = true;
                trayBalloon(L"Base Gamer continua ligado",
                            L"Ele fica aqui perto do relógio. Clique com o botão direito para sair.");
            }
            return 0;
        case WM_DESTROY:
            KillTimer(w, TIMER_UI);
            Shell_NotifyIconW(NIM_DELETE, &g_tray);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static void parseArgs(bool& tray) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&](int def) { return i + 1 < argc ? _wtoi(argv[++i]) : def; };
        if (a == L"--tray") tray = true;
        else if (a == L"--reaberto") g_restarts = next(1);
        else if (a == L"--monitor") g_cfg.monitor = next(-1) ;
        else if (a == L"--fps") g_cfg.fps = next(g_cfg.fps);
        else if (a == L"--bitrate") g_cfg.bitrateMbps = next(g_cfg.bitrateMbps);
        else if (a == L"--codec" && i + 1 < argc) {
            std::wstring c = argv[++i];
            g_cfg.codec = std::string(c.begin(), c.end());
        }
    }
    LocalFree(argv);
}

static HANDLE g_single = nullptr;

// Se o programa travar: anota no registro e abre de novo (escondido), para o PC continuar pronto para jogar.
static LONG WINAPI onCrash(EXCEPTION_POINTERS* e) {
    static std::atomic<bool> once{false};
    if (once.exchange(true)) return EXCEPTION_EXECUTE_HANDLER;
    logf("[erro] O Base Gamer travou (codigo 0x%08lX no endereco %p).\n", e->ExceptionRecord->ExceptionCode,
         e->ExceptionRecord->ExceptionAddress);
    PhoneOnlyAudio::restoreAfterCrash();
    if (g_restarts < 3) {
        logf("[erro] Abrindo de novo...\n");
        if (g_single) { ReleaseMutex(g_single); CloseHandle(g_single); g_single = nullptr; }
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tray --reaberto " + std::to_wstring(g_restarts + 1);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
    }
    TerminateProcess(GetCurrentProcess(), 1);
    return EXCEPTION_EXECUTE_HANDLER;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
    // Só um Base Gamer por vez: se já houver um aberto, mostra a janela dele.
    HANDLE single = CreateMutexW(nullptr, TRUE, L"BaseGamerHost_unico");
    g_single = single;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"BaseGamerHostWindow", nullptr);
        if (other) {
            ShowWindow(other, SW_SHOW);
            ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    logInit();
    logf("Base Gamer 1.6\n");
    SetUnhandledExceptionFilter(onCrash);
    // "Iniciar com o Windows" aponta sempre para este programa (ex.: depois de instalar numa pasta nova).
    if (isAutostartEnabled()) setAutostart(true);

    g_cfg = loadConfig();
    PhoneOnlyAudio::restoreAfterCrash();
    Library::get().rescan();
    bool tray = false;
    parseArgs(tray);
    if (g_restarts > 0) logf("[erro] Reaberto sozinho depois de travar (%d). Veja log-anterior.txt.\n", g_restarts);
    if (g_cfg.startMinimized) tray = true;
    g_scale = GetDpiForSystem() / 96.f;
    ui::loadFonts();

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(GetModuleHandleW(nullptr), MAKEINTRESOURCE(1));
    wc.hbrBackground = ui::bgBrush();
    wc.lpszClassName = L"BaseGamerHostWindow";
    RegisterClassExW(&wc);

    RECT r = {0, 0, S(820), S(530)};
    AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    CreateWindowExW(0, wc.lpszClassName, L"Base Gamer", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                    CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!tray) showWindow();

    startEngine();
    if (g_cfg.remoteEnabled) startRemote((uint16_t)g_cfg.port);
    else SetWindowTextW(g_lblRemote, L"Jogar fora de casa está desligado. O Base Gamer só funciona na rede de casa.");
    setVirtualDisplayAlways(g_cfg.virtualAlways);
    startVirtualDisplayManager();

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(g_wnd, &m) && !(g_libWnd && IsDialogMessageW(g_libWnd, &m))) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    stopEngine();
    stopVirtualDisplayManager();
    stopRemote();  // fecha a porta no roteador
    delete g_qr;
    timeEndPeriod(1);
    ReleaseMutex(single);
    return 0;
}
