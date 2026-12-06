#include "virtual_display.h"
#include "log.h"
#include <windows.h>
#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <mutex>
#include <fstream>
#include <sstream>
#include <vector>
#include <cwctype>

namespace bg {
namespace {

std::atomic<bool> g_running{false};
std::atomic<bool> g_always{false};
std::thread g_thread;
std::mutex g_nameMutex;
std::wstring g_captureName;  // tela de transmissão no modo "sempre ligada"

// A tela virtual se apresenta ao Windows como o monitor "MTT1337" (EDID do Virtual Display Driver).
bool isVirtualTarget(const LUID& adapter, UINT32 targetId) {
    DISPLAYCONFIG_TARGET_DEVICE_NAME tn{};
    tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    tn.header.size = sizeof(tn);
    tn.header.adapterId = adapter;
    tn.header.id = targetId;
    if (DisplayConfigGetDeviceInfo(&tn.header) != ERROR_SUCCESS) return false;
    std::wstring p = tn.monitorDevicePath;
    for (auto& c : p) c = (wchar_t)towupper(c);
    return p.find(L"MTT1337") != std::wstring::npos;
}

bool query(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO>& paths, std::vector<DISPLAYCONFIG_MODE_INFO>& modes) {
    for (int i = 0; i < 4; i++) {
        UINT32 np = 0, nm = 0;
        if (GetDisplayConfigBufferSizes(flags, &np, &nm) != ERROR_SUCCESS) return false;
        paths.resize(np);
        modes.resize(nm);
        LONG r = QueryDisplayConfig(flags, &np, paths.data(), &nm, modes.data(), nullptr);
        if (r == ERROR_INSUFFICIENT_BUFFER) continue;
        if (r != ERROR_SUCCESS) return false;
        paths.resize(np);
        modes.resize(nm);
        return true;
    }
    return false;
}

// Nome do Windows (\\.\DISPLAYn) da tela ligada a este caminho.
std::wstring gdiName(const DISPLAYCONFIG_PATH_INFO& p) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn{};
    sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    sn.header.size = sizeof(sn);
    sn.header.adapterId = p.sourceInfo.adapterId;
    sn.header.id = p.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS) return L"";
    return sn.viewGdiDeviceName;
}

// Quantas telas virtuais o driver está configurado para criar (arquivo de configuração dele).
int configuredCount() {
    std::ifstream f("C:\\VirtualDisplayDriver\\vdd_settings.xml");
    if (!f) return -1;
    std::stringstream ss;
    ss << f.rdbuf();
    std::string t = ss.str();
    size_t a = t.find("<count>");
    if (a == std::string::npos) return -1;
    return atoi(t.c_str() + a + 7);
}

// Pede ao driver da tela virtual para criar [n] telas (ele grava a configuração e se reinicia).
bool requestCount(int n) {
    HANDLE h = CreateFileW(L"\\\\.\\pipe\\MTTVirtualDisplayPipe", GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        logf("[tela virtual] Nao consegui falar com o driver da tela virtual (%lu)\n", GetLastError());
        return false;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
    std::wstring cmd = L"SETDISPLAYCOUNT " + std::to_wstring(n);
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)), &wrote, nullptr);
    CloseHandle(h);
    if (ok) logf("[tela virtual] Pedido ao driver: %d tela(s) virtual(is)\n", n);
    return ok != FALSE;
}

// Coloca a tela do caminho [originIdx] na posição (0,0), o que faz dela a principal.
bool makePrimary(std::vector<DISPLAYCONFIG_PATH_INFO>& paths, std::vector<DISPLAYCONFIG_MODE_INFO>& modes, size_t originIdx) {
    UINT32 mi = paths[originIdx].sourceInfo.modeInfoIdx;
    if (mi == DISPLAYCONFIG_PATH_MODE_IDX_INVALID || mi >= modes.size()) return false;
    POINTL o = modes[mi].sourceMode.position;
    for (auto& m : modes)
        if (m.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            m.sourceMode.position.x -= o.x;
            m.sourceMode.position.y -= o.y;
        }
    LONG r = SetDisplayConfig((UINT32)paths.size(), paths.data(), (UINT32)modes.size(), modes.data(),
                              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
    return r == ERROR_SUCCESS;
}

// Modo "sempre ligada": escolhe a tela de transmissão (a virtual de maior número) e garante que ela não seja
// a principal quando não há monitor (senão o jogo abriria nela, por baixo do OBS).
void updateAlwaysLayout(bool physicalActive) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    std::wstring name;
    if (query(QDC_ONLY_ACTIVE_PATHS, paths, modes)) {
        int cap = -1, other = -1;
        for (size_t i = 0; i < paths.size(); i++) {
            if (!isVirtualTarget(paths[i].targetInfo.adapterId, paths[i].targetInfo.id)) continue;
            if (cap < 0 || paths[i].targetInfo.id > paths[cap].targetInfo.id) {
                if (cap >= 0) other = cap;
                cap = (int)i;
            } else {
                other = (int)i;
            }
        }
        if (cap >= 0) {
            name = gdiName(paths[cap]);
            UINT32 mi = paths[cap].sourceInfo.modeInfoIdx;
            bool capIsPrimary = mi < modes.size() && modes[mi].sourceMode.position.x == 0 && modes[mi].sourceMode.position.y == 0;
            if (capIsPrimary && !physicalActive && other >= 0) {
                if (makePrimary(paths, modes, (size_t)other))
                    logf("[tela virtual] Jogo vai para a tela virtual 1; a tela virtual 2 fica para a transmissao.\n");
            }
        }
    }
    std::lock_guard<std::mutex> lock(g_nameMutex);
    if (name != g_captureName && !name.empty()) logf("[tela virtual] Tela de transmissao: %ls\n", name.c_str());
    g_captureName = name;
}

struct State {
    bool installed = false;          // a tela virtual existe
    bool virtualActive = false;      // está ligada (faz parte da área de trabalho)
    bool physicalConnected = false;  // algum monitor de verdade conectado
    bool physicalActive = false;     // algum monitor de verdade ligado na área de trabalho
};

State readState() {
    State s;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    if (!query(QDC_ALL_PATHS, paths, modes)) return s;
    std::map<std::pair<UINT64, UINT32>, bool> seen;  // (adaptador, saída) -> é virtual
    for (auto& p : paths) {
        auto key = std::make_pair(((UINT64)(UINT32)p.targetInfo.adapterId.HighPart << 32) | p.targetInfo.adapterId.LowPart,
                                  p.targetInfo.id);
        auto it = seen.find(key);
        bool virt = it != seen.end() ? it->second : (seen[key] = isVirtualTarget(p.targetInfo.adapterId, p.targetInfo.id));
        bool active = (p.flags & DISPLAYCONFIG_PATH_ACTIVE) != 0;
        if (virt) {
            if (p.targetInfo.targetAvailable) s.installed = true;
            if (active) s.virtualActive = true;
        } else {
            if (p.targetInfo.targetAvailable) s.physicalConnected = true;
            if (active) s.physicalActive = true;
        }
    }
    return s;
}

// Tira a tela virtual da área de trabalho, mantendo os monitores de verdade como estão.
bool detachVirtual() {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    if (!query(QDC_ONLY_ACTIVE_PATHS, paths, modes)) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> keep;
    for (auto& p : paths)
        if (!isVirtualTarget(p.targetInfo.adapterId, p.targetInfo.id)) keep.push_back(p);
    if (keep.empty() || keep.size() == paths.size()) return false;

    // Copia só os modos usados pelos caminhos que ficam (e renumera).
    std::vector<DISPLAYCONFIG_MODE_INFO> newModes;
    std::map<UINT32, UINT32> remap;
    auto use = [&](UINT32& idx) {
        if (idx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID || idx >= modes.size()) return;
        auto it = remap.find(idx);
        if (it == remap.end()) {
            remap[idx] = (UINT32)newModes.size();
            newModes.push_back(modes[idx]);
            idx = (UINT32)newModes.size() - 1;
        } else {
            idx = it->second;
        }
    };
    for (auto& p : keep) {
        use(p.sourceInfo.modeInfoIdx);
        use(p.targetInfo.modeInfoIdx);
    }
    // Se a tela virtual era a principal (posição 0,0), passa o posto para o primeiro monitor de verdade.
    bool haveOrigin = false;
    for (auto& m : newModes)
        if (m.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE && m.sourceMode.position.x == 0 && m.sourceMode.position.y == 0)
            haveOrigin = true;
    if (!haveOrigin) {
        POINTL o{};
        bool found = false;
        for (auto& p : keep) {
            UINT32 i = p.sourceInfo.modeInfoIdx;
            if (i != DISPLAYCONFIG_PATH_MODE_IDX_INVALID && i < newModes.size()) {
                o = newModes[i].sourceMode.position;
                found = true;
                break;
            }
        }
        if (found)
            for (auto& m : newModes)
                if (m.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
                    m.sourceMode.position.x -= o.x;
                    m.sourceMode.position.y -= o.y;
                }
    }
    LONG r = SetDisplayConfig((UINT32)keep.size(), keep.data(), (UINT32)newModes.size(), newModes.data(),
                              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
    if (r != ERROR_SUCCESS) logf("[tela virtual] Nao consegui desligar a tela virtual (%ld)\n", r);
    return r == ERROR_SUCCESS;
}

// Nenhum monitor de verdade: liga a tela virtual (o Windows "estende" para a única tela que existe).
bool attachVirtual() {
    LONG r = SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND);
    if (r != ERROR_SUCCESS) logf("[tela virtual] Nao consegui ligar a tela virtual (%ld)\n", r);
    return r == ERROR_SUCCESS;
}

void loop() {
    bool announced = false;
    int wantDetach = 0, wantAttach = 0;
    int countAskedFor = 0;
    while (g_running) {
        State s = readState();
        bool always = g_always;
        if (s.installed && !announced) {
            logf("[tela virtual] Instalada: liga sozinha quando nenhum monitor estiver conectado.\n");
            announced = true;
        }
        // Quantidade de telas virtuais: 2 no modo "sempre ligada", 1 no automático.
        int want = always ? 2 : 1;
        int have = configuredCount();
        if (s.installed && have > 0 && have != want && countAskedFor != want) {
            requestCount(want);
            countAskedFor = want;
        }
        if (always) {
            // Sempre ligada: se estiver desligada, liga (estende a área de trabalho para ela).
            wantDetach = 0;
            wantAttach = (s.installed && !s.virtualActive) ? wantAttach + 1 : 0;
            if (wantAttach >= 2) {
                if (attachVirtual()) logf("[tela virtual] Tela virtual ligada (modo sempre ligada).\n");
                wantAttach = -10;
            }
            if (s.virtualActive) updateAlwaysLayout(s.physicalActive);
        } else {
            {
                std::lock_guard<std::mutex> lock(g_nameMutex);
                g_captureName.clear();
            }
            // Só age se a situação continuar igual por 2 verificações seguidas (~4 s): evita brigar com o
            // Windows no meio de uma troca de tela.
            wantDetach = (s.installed && s.virtualActive && s.physicalActive) ? wantDetach + 1 : 0;
            wantAttach = (s.installed && !s.virtualActive && !s.physicalConnected) ? wantAttach + 1 : 0;
            if (wantDetach >= 2) {
                if (detachVirtual()) logf("[tela virtual] Monitor conectado: tela virtual desligada.\n");
                wantDetach = -10;  // espera ~20 s antes de tentar de novo se não deu certo
            } else if (wantAttach >= 2) {
                if (attachVirtual()) logf("[tela virtual] Nenhum monitor conectado: tela virtual ligada.\n");
                wantAttach = -10;
            }
        }
        for (int i = 0; i < 20 && g_running; i++) Sleep(100);
    }
}

}  // namespace

void startVirtualDisplayManager() {
    if (g_running.exchange(true)) return;
    g_thread = std::thread(loop);
}

void setVirtualDisplayAlways(bool on) { g_always = on; }

std::wstring virtualCaptureDisplay() {
    if (!g_always) return L"";
    std::lock_guard<std::mutex> lock(g_nameMutex);
    return g_captureName;
}

void stopVirtualDisplayManager() {
    if (!g_running.exchange(false)) return;
    if (g_thread.joinable()) g_thread.join();
}

}  // namespace bg
