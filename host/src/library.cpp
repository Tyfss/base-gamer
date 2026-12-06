#include "library.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wincodec.h>
#include <shobjidl.h>
#include <objbase.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include "log.h"

namespace bg {

namespace {

std::mutex g_mutex;
std::vector<Game> g_games;
std::map<std::string, std::vector<uint8_t>> g_covers;

// ---------------- texto ----------------

std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::wstring lowerW(std::wstring s) {
    CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

// Arquivos com caminho Unicode (pastas com acento) pela API do Windows.
bool readBytes(const std::wstring& path, std::vector<uint8_t>& out, size_t maxBytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && (size_t)size.QuadPart <= maxBytes;
    if (ok) {
        out.resize((size_t)size.QuadPart);
        DWORD got = 0;
        ok = ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    }
    CloseHandle(h);
    return ok;
}

bool readFile(const std::wstring& path, std::string& out) {
    std::vector<uint8_t> b;
    if (!readBytes(path, b, 16 * 1024 * 1024)) return false;
    out.assign((const char*)b.data(), b.size());
    return true;
}

bool writeFile(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(h, data.data(), (DWORD)data.size(), &put, nullptr) && put == data.size();
    CloseHandle(h);
    return ok;
}

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring appData() {
    wchar_t buf[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, buf))) return L".";
    std::wstring dir = std::wstring(buf) + L"\\BaseGamer";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring listFile() { return appData() + L"\\jogos.txt"; }

// Valor de "chave" "valor" num arquivo da Steam (formato VDF/ACF), a partir de [from].
std::string vdfValue(const std::string& text, const std::string& key, size_t from = 0, size_t* next = nullptr) {
    std::string k = "\"" + key + "\"";
    size_t p = from;
    while ((p = text.find(k, p)) != std::string::npos) {
        size_t q = text.find('"', p + k.size());
        if (q == std::string::npos) return "";
        // só aceita se entre a chave e o valor houver só espaços
        bool ok = true;
        for (size_t i = p + k.size(); i < q; i++)
            if (!isspace((unsigned char)text[i])) { ok = false; break; }
        if (!ok) { p += k.size(); continue; }
        std::string v;
        size_t i = q + 1;
        for (; i < text.size() && text[i] != '"'; i++) {
            if (text[i] == '\\' && i + 1 < text.size()) { v += text[++i]; continue; }
            v += text[i];
        }
        if (next) *next = i + 1;
        return v;
    }
    return "";
}

// Valor de "chave": "texto" num JSON simples (manifestos da Epic).
std::string jsonValue(const std::string& text, const std::string& key) {
    std::string k = "\"" + key + "\"";
    size_t p = text.find(k);
    if (p == std::string::npos) return "";
    p = text.find(':', p + k.size());
    if (p == std::string::npos) return "";
    p = text.find_first_not_of(" \t\r\n", p + 1);
    if (p == std::string::npos) return "";
    if (text[p] != '"') {  // número ou true/false
        size_t e = text.find_first_of(",}\r\n", p);
        return text.substr(p, e - p);
    }
    std::string v;
    for (size_t i = p + 1; i < text.size() && text[i] != '"'; i++) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            char c = text[++i];
            v += (c == 'n') ? '\n' : (c == 't') ? '\t' : c;
            continue;
        }
        v += text[i];
    }
    return v;
}

std::string hash8(const std::wstring& s) {
    uint32_t h = 2166136261u;
    for (wchar_t c : lowerW(s)) { h ^= (uint32_t)c; h *= 16777619u; }
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%08x", h);
    return buf;
}

// ---------------- lista manual / escondidos ----------------

struct Saved {
    std::vector<std::pair<std::string, std::wstring>> manual;  // nome, exe
    std::set<std::string> hidden;
};

Saved loadSaved() {
    Saved s;
    std::string text;
    if (!readFile(listFile(), text)) return s;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        std::string kind = line.substr(0, t1);
        std::string rest = line.substr(t1 + 1);
        if (kind == "esconder") s.hidden.insert(rest);
        else if (kind == "jogo") {
            size_t t2 = rest.find('\t');
            if (t2 == std::string::npos) continue;
            s.manual.push_back({rest.substr(0, t2), wide(rest.substr(t2 + 1))});
        }
    }
    return s;
}

void writeSaved(const Saved& s) {
    std::string out = "# Base Gamer - jogos adicionados a mao (jogo<TAB>nome<TAB>caminho) e escondidos (esconder<TAB>id)\n";
    for (auto& m : s.manual) out += "jogo\t" + m.first + "\t" + utf8(m.second) + "\n";
    for (auto& h : s.hidden) out += "esconder\t" + h + "\n";
    writeFile(listFile(), out);
}

// ---------------- Steam ----------------

std::wstring steamPath() {
    wchar_t buf[MAX_PATH] = {};
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, buf, &size) ==
        ERROR_SUCCESS) {
        std::wstring p = buf;
        std::replace(p.begin(), p.end(), L'/', L'\\');
        return p;
    }
    return L"";
}

std::wstring findSteamCover(const std::wstring& steam, const std::string& appid) {
    std::wstring cache = steam + L"\\appcache\\librarycache\\";
    std::wstring id = wide(appid);
    // formato antigo: <appid>_library_600x900.jpg
    for (auto name : {L"_library_600x900.jpg", L"_header.jpg"}) {
        std::wstring p = cache + id + name;
        if (exists(p)) return p;
    }
    // formato novo: <appid>\...\library_600x900.jpg (às vezes numa subpasta com nome aleatório)
    std::wstring dir = cache + id;
    for (auto want : {L"library_600x900.jpg", L"header.jpg"}) {
        std::wstring direct = dir + L"\\" + want;
        if (exists(direct)) return direct;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        std::wstring found;
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') {
                std::wstring p = dir + L"\\" + fd.cFileName + L"\\" + want;
                if (exists(p)) { found = p; break; }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (!found.empty()) return found;
    }
    return L"";
}

void scanSteam(std::vector<Game>& out) {
    std::wstring steam = steamPath();
    if (steam.empty()) return;
    std::vector<std::wstring> libs = {steam};
    std::string vdf;
    if (readFile(steam + L"\\steamapps\\libraryfolders.vdf", vdf)) {
        size_t pos = 0;
        for (;;) {
            size_t next = 0;
            std::string p = vdfValue(vdf, "path", pos, &next);
            if (p.empty()) break;
            std::wstring w = wide(p);
            std::replace(w.begin(), w.end(), L'/', L'\\');
            if (std::none_of(libs.begin(), libs.end(), [&](const std::wstring& x) { return lowerW(x) == lowerW(w); }))
                libs.push_back(w);
            pos = next;
        }
    }
    for (auto& lib : libs) {
        std::wstring apps = lib + L"\\steamapps\\";
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((apps + L"appmanifest_*.acf").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            std::string acf;
            if (!readFile(apps + fd.cFileName, acf)) continue;
            std::string appid = vdfValue(acf, "appid");
            std::string name = vdfValue(acf, "name");
            std::string dir = vdfValue(acf, "installdir");
            if (appid.empty() || name.empty()) continue;
            // ferramentas da Steam que não são jogos
            if (appid == "228980" || name.find("Redistributable") != std::string::npos ||
                name.find("Steamworks") != std::string::npos || name.find("Proton") != std::string::npos ||
                name.find("Steam Linux Runtime") != std::string::npos)
                continue;
            Game g;
            g.id = "steam:" + appid;
            g.name = name;
            g.source = "STEAM";
            g.folder = apps + L"common\\" + wide(dir);
            g.launch = L"steam://rungameid/" + wide(appid);
            g.coverFile = findSteamCover(steam, appid);
            out.push_back(g);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

// ---------------- Epic ----------------

void scanEpic(std::vector<Game>& out) {
    wchar_t pd[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, 0, pd))) return;
    std::wstring dir = std::wstring(pd) + L"\\Epic\\EpicGamesLauncher\\Data\\Manifests\\";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*.item").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::string j;
        if (!readFile(dir + fd.cFileName, j)) continue;
        std::string name = jsonValue(j, "DisplayName");
        std::string app = jsonValue(j, "AppName");
        std::string loc = jsonValue(j, "InstallLocation");
        std::string exe = jsonValue(j, "LaunchExecutable");
        std::string ns = jsonValue(j, "CatalogNamespace");
        std::string item = jsonValue(j, "CatalogItemId");
        if (name.empty() || app.empty() || exe.empty() || jsonValue(j, "bIsIncompleteInstall") == "true") continue;
        Game g;
        g.id = "epic:" + app;
        g.name = name;
        g.source = "EPIC";
        g.folder = wide(loc);
        std::replace(g.folder.begin(), g.folder.end(), L'/', L'\\');
        g.exe = g.folder + L"\\" + wide(exe);
        std::replace(g.exe.begin(), g.exe.end(), L'/', L'\\');
        std::string uri = "com.epicgames.launcher://apps/" +
                          (ns.empty() || item.empty() ? app : ns + "%3A" + item + "%3A" + app) +
                          "?action=launch&silent=true";
        g.launch = wide(uri);
        out.push_back(g);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// ---------------- processos (jogo aberto? fechar) ----------------

// Pastas largas demais para "fechar tudo o que roda daqui" (um jogo manual salvo direto nelas fecharia
// outros programas): Windows, Arquivos de Programas, a pasta do usuário, Área de Trabalho, Downloads...
static bool tooBroadFolder(const std::wstring& prefix) {
    static const KNOWNFOLDERID ids[] = {FOLDERID_Windows, FOLDERID_ProgramFiles, FOLDERID_ProgramFilesX86,
                                        FOLDERID_Profile, FOLDERID_Desktop, FOLDERID_Downloads, FOLDERID_Documents,
                                        FOLDERID_PublicDesktop, FOLDERID_LocalAppData, FOLDERID_RoamingAppData};
    for (const auto& id : ids) {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
            std::wstring k = lowerW(p);
            CoTaskMemFree(p);
            if (k.empty()) continue;
            if (k.back() != L'\\') k += L'\\';
            if (prefix == k) return true;
            if (id == FOLDERID_Windows && prefix.rfind(k, 0) == 0) return true;  // nada dentro do Windows
        }
    }
    return false;
}

std::vector<DWORD> processesIn(const std::wstring& folder) {
    std::vector<DWORD> pids;
    if (folder.size() < 4) return pids;  // nunca uma pasta raiz
    std::wstring prefix = lowerW(folder);
    if (prefix.back() != L'\\') prefix += L'\\';
    if (tooBroadFolder(prefix)) return pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!p) continue;
            wchar_t path[MAX_PATH * 2];
            DWORD len = MAX_PATH * 2;
            if (QueryFullProcessImageNameW(p, 0, path, &len) && lowerW(std::wstring(path, len)).rfind(prefix, 0) == 0)
                pids.push_back(pe.th32ProcessID);
            CloseHandle(p);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

struct WinSearch { std::set<DWORD> pids; std::vector<HWND> wins; };

BOOL CALLBACK collectWindows(HWND w, LPARAM lp) {
    auto* s = (WinSearch*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (s->pids.count(pid) && IsWindowVisible(w) && GetWindow(w, GW_OWNER) == nullptr) s->wins.push_back(w);
    return TRUE;
}

std::vector<HWND> windowsOf(const std::vector<DWORD>& pids) {
    WinSearch s;
    s.pids.insert(pids.begin(), pids.end());
    EnumWindows(collectWindows, (LPARAM)&s);
    return s.wins;
}

// ---------------- trazer o jogo para a frente ----------------
// Muitos jogos só leem o controle quando a janela deles está "na frente" (com foco). Quando o jogo é
// aberto pelo celular, o Windows às vezes deixa ele atrás de outra janela; e o Windows não deixa um
// programa simplesmente roubar a frente. Os truques abaixo são os usados por programas de streaming.

HWND mainWindowOf(const std::wstring& folder) {
    auto pids = processesIn(folder);
    if (pids.empty()) return nullptr;
    HWND best = nullptr;
    long bestArea = 0;
    for (HWND w : windowsOf(pids)) {
        RECT r;
        if (!GetWindowRect(w, &r)) continue;
        long area = (long)(r.right - r.left) * (r.bottom - r.top);
        if (area > bestArea) { bestArea = area; best = w; }
    }
    return best;
}

bool forceForeground(HWND w, bool clickIfNeeded) {
    if (!w) return false;
    if (GetForegroundWindow() == w) return true;
    if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
    // Um "Alt" falso conta como entrada do usuário e libera a troca da janela da frente.
    INPUT alt[2] = {};
    alt[0].type = INPUT_KEYBOARD;
    alt[0].ki.wVk = VK_MENU;
    alt[1] = alt[0];
    alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, alt, sizeof(INPUT));
    HWND fg = GetForegroundWindow();
    DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    DWORD me = GetCurrentThreadId();
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, TRUE);
    SetForegroundWindow(w);
    BringWindowToTop(w);
    SetFocus(w);
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, FALSE);
    if (GetForegroundWindow() == w || !clickIfNeeded) return GetForegroundWindow() == w;
    // Último recurso: um clique no meio da janela do jogo (como se você clicasse no PC).
    RECT r;
    if (!GetWindowRect(w, &r)) return false;
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    INPUT m[3] = {};
    for (auto& i : m) i.type = INPUT_MOUSE;
    m[0].mi.dx = (LONG)((cx - vx) * 65535.0 / (vw - 1));
    m[0].mi.dy = (LONG)((cy - vy) * 65535.0 / (vh - 1));
    m[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    m[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    m[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(3, m, sizeof(INPUT));
    Sleep(150);
    return GetForegroundWindow() == w;
}

// ---------------- ícone do .exe → PNG (capa dos jogos sem imagem) ----------------

std::vector<uint8_t> exeIconPng(const std::wstring& exe) {
    std::vector<uint8_t> out;
    HICON icon = nullptr;
    UINT id = 0;
    if (PrivateExtractIconsW(exe.c_str(), 0, 256, 256, &icon, &id, 1, 0) != 1 || !icon) return out;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr;
    IWICBitmap* bmp = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IStream* stream = nullptr;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) break;
        if (FAILED(f->CreateBitmapFromHICON(icon, &bmp))) break;
        if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) break;
        if (FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) break;
        if (FAILED(enc->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(enc->CreateNewFrame(&frame, nullptr))) break;
        if (FAILED(frame->Initialize(nullptr))) break;
        if (FAILED(frame->WriteSource(bmp, nullptr))) break;
        if (FAILED(frame->Commit()) || FAILED(enc->Commit())) break;
        HGLOBAL mem = nullptr;
        if (FAILED(GetHGlobalFromStream(stream, &mem))) break;
        SIZE_T size = GlobalSize(mem);
        void* data = GlobalLock(mem);
        if (data && size > 0) out.assign((uint8_t*)data, (uint8_t*)data + size);
        GlobalUnlock(mem);
    } while (false);
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    if (bmp) bmp->Release();
    if (f) f->Release();
    DestroyIcon(icon);
    return out;
}

std::string exeDisplayName(const std::wstring& exe) {
    // Nome "bonito" do executável (Descrição do arquivo); se não tiver, o nome do arquivo.
    DWORD dummy = 0;
    DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &dummy);
    if (size > 0) {
        std::vector<uint8_t> buf(size);
        if (GetFileVersionInfoW(exe.c_str(), 0, size, buf.data())) {
            struct { WORD lang, cp; } *tr = nullptr;
            UINT len = 0;
            if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &len) && len >= 4) {
                wchar_t q[64];
                std::swprintf(q, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->lang, tr->cp);
                wchar_t* desc = nullptr;
                UINT dl = 0;
                if (VerQueryValueW(buf.data(), q, (void**)&desc, &dl) && dl > 1) {
                    std::wstring d(desc);
                    while (!d.empty() && iswspace(d.back())) d.pop_back();
                    if (d.size() >= 2 && d.size() <= 60) return utf8(d);
                }
            }
        }
    }
    std::wstring file = exe.substr(exe.find_last_of(L"\\/") + 1);
    size_t dot = file.find_last_of(L'.');
    return utf8(dot == std::wstring::npos ? file : file.substr(0, dot));
}

// Atalho .lnk -> caminho do programa de verdade (para achar a pasta do jogo e o ícone).
std::wstring resolveShortcut(const std::wstring& lnk) {
    std::wstring out;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IShellLinkW* sl = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) {
        IPersistFile* pf = nullptr;
        if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) {
            if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
                wchar_t target[MAX_PATH * 2] = {};
                if (SUCCEEDED(sl->GetPath(target, MAX_PATH * 2, nullptr, 0))) out = target;
            }
            pf->Release();
        }
        sl->Release();
    }
    return out;
}

bool endsWithI(const std::wstring& s, const wchar_t* ext) {
    std::wstring e = ext;
    return s.size() >= e.size() && lowerW(s.substr(s.size() - e.size())) == lowerW(e);
}

}  // namespace

// ======================================================================

Library& Library::get() {
    static Library lib;
    return lib;
}

void Library::rescan() {
    std::vector<Game> all;
    scanSteam(all);
    scanEpic(all);
    Saved s = loadSaved();
    for (auto& m : s.manual) {
        Game g;
        g.id = "exe:" + hash8(m.second);
        g.name = m.first;
        g.source = "PC";
        g.launch = m.second;
        if (endsWithI(m.second, L".exe")) {
            g.exe = m.second;
            g.folder = m.second.substr(0, m.second.find_last_of(L"\\/"));
        }  // atalhos de internet (.url, ex.: steam://) só abrem: sem pasta, não dá para saber se estão abertos
        all.push_back(g);
    }
    all.erase(std::remove_if(all.begin(), all.end(), [&](const Game& g) { return s.hidden.count(g.id) > 0; }),
              all.end());
    std::sort(all.begin(), all.end(), [](const Game& a, const Game& b) {
        return lowerW(wide(a.name)) < lowerW(wide(b.name));
    });
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_games = all;
        g_covers.clear();
    }
    version_++;
    logf("[jogos] %d jogo(s) na biblioteca\n", (int)all.size());
}

std::vector<Game> Library::games() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_games;
}

bool Library::find(const std::string& id, Game& out) {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto& g : g_games)
        if (g.id == id) { out = g; return true; }
    return false;
}

std::string Library::addExe(const std::wstring& chosen) {
    std::wstring path = chosen;
    if (endsWithI(chosen, L".lnk")) {  // atalho da área de trabalho: usa o programa que ele abre
        std::wstring t = resolveShortcut(chosen);
        if (!t.empty()) path = t;
    }
    Saved s = loadSaved();
    std::string name = endsWithI(path, L".exe") ? exeDisplayName(path)
                                                : utf8(path.substr(path.find_last_of(L"\\/") + 1,
                                                                   path.find_last_of(L'.') - path.find_last_of(L"\\/") - 1));
    for (auto& m : s.manual)
        if (lowerW(m.second) == lowerW(path)) return m.first;  // já estava
    s.manual.push_back({name, path});
    s.hidden.erase("exe:" + hash8(path));
    writeSaved(s);
    rescan();
    return name;
}

void Library::remove(const std::string& id) {
    Saved s = loadSaved();
    if (id.rfind("exe:", 0) == 0) {
        s.manual.erase(std::remove_if(s.manual.begin(), s.manual.end(),
                                      [&](auto& m) { return "exe:" + hash8(m.second) == id; }),
                       s.manual.end());
    } else {
        s.hidden.insert(id);
    }
    writeSaved(s);
    rescan();
}

void Library::unhideAll() {
    Saved s = loadSaved();
    s.hidden.clear();
    writeSaved(s);
    rescan();
}

bool Library::launch(const std::string& id, std::string& err) {
    Game g;
    if (!find(id, g)) { err = "jogo nao encontrado no PC"; return false; }
    // Já aberto? Só traz para a frente.
    if (!processesIn(g.folder).empty()) {
        forceForeground(mainWindowOf(g.folder), true);
        logf("[jogos] %s ja estava aberto: trazido para a frente\n", g.name.c_str());
        return true;
    }
    std::wstring dir = g.exe.empty() ? L"" : g.folder;
    HINSTANCE r = ShellExecuteW(nullptr, L"open", g.launch.c_str(), nullptr, dir.empty() ? nullptr : dir.c_str(),
                                SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) {
        err = "o Windows nao conseguiu abrir (" + std::to_string((INT_PTR)r) + ")";
        logf("[jogos] Falha ao abrir %s: %s\n", g.name.c_str(), err.c_str());
        return false;
    }
    logf("[jogos] Abrindo %s (pedido do celular)\n", g.name.c_str());
    // Vigia por até 2 min: quando a janela do jogo aparecer, garante que ela fique na frente
    // (para o controle funcionar sem precisar clicar no PC).
    if (!g.folder.empty()) {
        std::thread([g] {
            int okInARow = 0;
            for (int i = 0; i < 120 && okInARow < 4; i++) {
                Sleep(1000);
                HWND w = mainWindowOf(g.folder);
                if (!w) { okInARow = 0; continue; }
                if (GetForegroundWindow() == w) { okInARow++; continue; }
                okInARow = 0;
                if (forceForeground(w, i >= 5))  // o clique só depois de alguns segundos (tela de abertura)
                    logf("[jogos] %s trazido para a frente\n", g.name.c_str());
            }
        }).detach();
    }
    return true;
}

bool Library::focus(const std::string& id) {
    Game g;
    if (!find(id, g) || g.folder.empty()) return false;
    HWND w = mainWindowOf(g.folder);
    if (!w) return false;
    bool ok = forceForeground(w, true);
    logf("[jogos] Trazer %s para a frente: %s\n", g.name.c_str(), ok ? "ok" : "o Windows nao deixou");
    return ok;
}

void Library::sendKeys(const std::string& combo) {
    if (combo != "altenter") return;
    INPUT k[4] = {};
    for (auto& i : k) i.type = INPUT_KEYBOARD;
    k[0].ki.wVk = VK_MENU;
    k[1].ki.wVk = VK_RETURN;
    k[2].ki.wVk = VK_RETURN; k[2].ki.dwFlags = KEYEVENTF_KEYUP;
    k[3].ki.wVk = VK_MENU; k[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, k, sizeof(INPUT));
    logf("[jogos] Alt+Enter enviado (tela cheia / janela)\n");
}

void Library::close(const std::string& id) {
    Game g;
    if (!find(id, g)) return;
    std::thread([g] {
        auto pids = processesIn(g.folder);
        if (pids.empty()) return;
        logf("[jogos] Fechando %s (pedido do celular)\n", g.name.c_str());
        for (HWND w : windowsOf(pids)) PostMessageW(w, WM_CLOSE, 0, 0);
        for (int i = 0; i < 60; i++) {  // espera até 6 s o jogo fechar sozinho (salvar etc.)
            Sleep(100);
            if (processesIn(g.folder).empty()) return;
        }
        for (DWORD pid : processesIn(g.folder)) {
            HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (p) { TerminateProcess(p, 0); CloseHandle(p); }
        }
        logf("[jogos] %s nao fechou sozinho: encerrado\n", g.name.c_str());
    }).detach();
}

std::vector<uint8_t> Library::cover(const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto it = g_covers.find(id);
        if (it != g_covers.end()) return it->second;
    }
    Game g;
    if (!find(id, g)) return {};
    std::vector<uint8_t> bytes;
    if (!g.coverFile.empty()) readBytes(g.coverFile, bytes, 600 * 1024);
    if (bytes.empty() && !g.exe.empty()) bytes = exeIconPng(g.exe);
    std::lock_guard<std::mutex> lock(g_mutex);
    g_covers[id] = bytes;
    return bytes;
}

}  // namespace bg
