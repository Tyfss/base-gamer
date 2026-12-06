#pragma once
// Visual "fliperama" da janela do PC — o mesmo do app do celular (fundo roxo escuro, bordas neon,
// fontes Press Start 2P e VT323, embutidas no programa).
#include <windows.h>

namespace bg::ui {

constexpr COLORREF BG = RGB(0x14, 0x00, 0x2e);
constexpr COLORREF PANEL = RGB(0x1d, 0x06, 0x40);
constexpr COLORREF GRID = RGB(0x2a, 0x0a, 0x5e);
constexpr COLORREF CYAN = RGB(0x00, 0xe5, 0xff);
constexpr COLORREF PINK = RGB(0xff, 0x4f, 0xd8);
constexpr COLORREF YELLOW = RGB(0xff, 0xd2, 0x3f);
constexpr COLORREF GREEN = RGB(0x7c, 0xff, 0x4f);
constexpr COLORREF RED = RGB(0xff, 0x55, 0x55);
constexpr COLORREF WHITE = RGB(0xff, 0xff, 0xff);
constexpr COLORREF DIM = RGB(0x9a, 0x8c, 0xc0);
constexpr COLORREF LOGBG = RGB(0x0c, 0x00, 0x1c);

void loadFonts();                    // fontes embutidas (recursos 101 e 102)
HFONT pixelFont(int px);             // Press Start 2P (títulos, botões)
HFONT textFont(int px);              // VT323 (textos)
HBRUSH bgBrush();
HBRUSH logBrush();
void darkTitleBar(HWND w);           // barra de título escura (Windows 10/11)
void darkControl(HWND c, bool combo);  // listas e caixas de escolha no tema escuro do Windows

// Botões desenhados à mão (BS_OWNERDRAW). accent = cor da borda/texto.
void setAccent(HWND button, COLORREF accent);
// Caixas de marcar desenhadas à mão (também BS_OWNERDRAW): o clique troca o estado.
void makeCheck(HWND button, bool checked);
bool isCheck(HWND button);
bool getCheck(HWND button);
void setCheck(HWND button, bool on);
// Chamar no WM_DRAWITEM da janela. Devolve true se desenhou.
bool drawItem(const DRAWITEMSTRUCT* d);
// Chamar no WM_COMMAND (BN_CLICKED): troca o estado das caixas de marcar.
void onClicked(HWND button);

// Moldura com título (no lugar das "group box" do Windows), desenhada no WM_PAINT.
void panel(HDC dc, int x, int y, int w, int h, const wchar_t* title, COLORREF accent, HFONT titleFont);
// Texto com sombra (logotipo).
void shadowText(HDC dc, int x, int y, const wchar_t* text, HFONT f, COLORREF color, COLORREF shadow, int off);

}  // namespace bg::ui
