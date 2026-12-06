#include "theme.h"
#include <dwmapi.h>
#include <uxtheme.h>
#include <map>
#include <string>

namespace bg::ui {

static std::map<HWND, COLORREF> g_accent;
static std::map<HWND, bool> g_checks;

void loadFonts() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    for (int id : {101, 102}) {
        HRSRC r = FindResourceW(inst, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
        if (!r) continue;
        HGLOBAL h = LoadResource(inst, r);
        void* data = h ? LockResource(h) : nullptr;
        DWORD size = SizeofResource(inst, r);
        DWORD n = 0;
        if (data && size) AddFontMemResourceEx(data, size, nullptr, &n);
    }
}

static HFONT make(const wchar_t* face, int px) {
    // Fonte em pixel: sem suavização (ANTIALIASED desligado) fica nítida como no celular.
    return CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, 0, NONANTIALIASED_QUALITY, 0,
                       face);
}
HFONT pixelFont(int px) { return make(L"Press Start 2P", px); }
HFONT textFont(int px) { return make(L"VT323", px); }

HBRUSH bgBrush() {
    static HBRUSH b = CreateSolidBrush(BG);
    return b;
}
HBRUSH logBrush() {
    static HBRUSH b = CreateSolidBrush(LOGBG);
    return b;
}

void darkTitleBar(HWND w) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(w, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    COLORREF cap = BG, txt = YELLOW;
    DwmSetWindowAttribute(w, 35 /* DWMWA_CAPTION_COLOR (Windows 11) */, &cap, sizeof(cap));
    DwmSetWindowAttribute(w, 36 /* DWMWA_TEXT_COLOR */, &txt, sizeof(txt));
}

void darkControl(HWND c, bool combo) { SetWindowTheme(c, combo ? L"DarkMode_CFD" : L"DarkMode_Explorer", nullptr); }

void setAccent(HWND b, COLORREF accent) { g_accent[b] = accent; }

void makeCheck(HWND b, bool checked) { g_checks[b] = checked; }
bool isCheck(HWND b) { return g_checks.count(b) != 0; }
bool getCheck(HWND b) {
    auto it = g_checks.find(b);
    return it != g_checks.end() && it->second;
}
void setCheck(HWND b, bool on) {
    g_checks[b] = on;
    InvalidateRect(b, nullptr, TRUE);
}
void onClicked(HWND b) {
    auto it = g_checks.find(b);
    if (it == g_checks.end()) return;
    it->second = !it->second;
    InvalidateRect(b, nullptr, TRUE);
}

static void frame(HDC dc, RECT r, COLORREF c, int t) {
    HBRUSH br = CreateSolidBrush(c);
    RECT e;
    e = {r.left, r.top, r.right, r.top + t}; FillRect(dc, &e, br);
    e = {r.left, r.bottom - t, r.right, r.bottom}; FillRect(dc, &e, br);
    e = {r.left, r.top, r.left + t, r.bottom}; FillRect(dc, &e, br);
    e = {r.right - t, r.top, r.right, r.bottom}; FillRect(dc, &e, br);
    DeleteObject(br);
}

bool drawItem(const DRAWITEMSTRUCT* d) {
    if (d->CtlType != ODT_BUTTON) return false;
    HWND b = d->hwndItem;
    HDC dc = d->hDC;
    RECT r = d->rcItem;
    wchar_t text[256];
    GetWindowTextW(b, text, 256);
    bool pressed = (d->itemState & ODS_SELECTED) != 0;
    bool focus = (d->itemState & ODS_FOCUS) != 0;
    bool disabled = (d->itemState & ODS_DISABLED) != 0;
    SetBkMode(dc, TRANSPARENT);
    FillRect(dc, &r, bgBrush());

    if (isCheck(b)) {
        // [■] texto
        bool on = getCheck(b);
        int s = (r.bottom - r.top) - 6;
        if (s > 18) s = 18;
        RECT box = {r.left + 2, r.top + (r.bottom - r.top - s) / 2, r.left + 2 + s, 0};
        box.bottom = box.top + s;
        frame(dc, box, on ? GREEN : DIM, 2);
        if (on) {
            RECT in = {box.left + 4, box.top + 4, box.right - 4, box.bottom - 4};
            HBRUSH g = CreateSolidBrush(GREEN);
            FillRect(dc, &in, g);
            DeleteObject(g);
        }
        SetTextColor(dc, WHITE);
        RECT tr = {box.right + 8, r.top, r.right, r.bottom};
        DrawTextW(dc, text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (focus) {
            RECT f = r;
            f.left = box.right + 4;
            frame(dc, f, GRID, 1);
        }
        return true;
    }

    COLORREF a = g_accent.count(b) ? g_accent[b] : CYAN;
    if (disabled) a = GRID;
    if (pressed) {
        HBRUSH fb = CreateSolidBrush(a);
        FillRect(dc, &r, fb);
        DeleteObject(fb);
    }
    frame(dc, r, a, 2);
    if (focus && !pressed) {
        RECT f = {r.left + 4, r.top + 4, r.right - 4, r.bottom - 4};
        frame(dc, f, GRID, 1);
    }
    SetTextColor(dc, pressed ? BG : (disabled ? DIM : a));
    DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    return true;
}

void panel(HDC dc, int x, int y, int w, int h, const wchar_t* title, COLORREF accent, HFONT titleFont) {
    RECT r = {x, y, x + w, y + h};
    frame(dc, r, accent, 2);
    if (!title || !*title) return;
    HGDIOBJ old = SelectObject(dc, titleFont);
    SIZE sz{};
    GetTextExtentPoint32W(dc, title, (int)wcslen(title), &sz);
    RECT tb = {x + 12, y - sz.cy / 2 - 2, x + 12 + sz.cx + 12, y + sz.cy / 2 + 2};
    FillRect(dc, &tb, bgBrush());
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, YELLOW);
    TextOutW(dc, x + 18, y - sz.cy / 2, title, (int)wcslen(title));
    SelectObject(dc, old);
}

void shadowText(HDC dc, int x, int y, const wchar_t* text, HFONT f, COLORREF color, COLORREF shadow, int off) {
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, shadow);
    TextOutW(dc, x + off, y + off, text, (int)wcslen(text));
    SetTextColor(dc, color);
    TextOutW(dc, x, y, text, (int)wcslen(text));
    SelectObject(dc, old);
}

}  // namespace bg::ui
