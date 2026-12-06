#include "config.h"
#include <windows.h>
#include <shlobj.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <vector>
#include <cstdio>
#include <atomic>
#include <string>
#include "crypto.h"

namespace bg {

static std::wstring configPath() {
    wchar_t appdata[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appdata))) return L"config.ini";
    std::wstring dir = std::wstring(appdata) + L"\\BaseGamer";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\config.ini";
}

static int readInt(const std::wstring& path, const wchar_t* key, int def) {
    return (int)GetPrivateProfileIntW(L"host", key, def, path.c_str());
}

static std::string readStr(const std::wstring& path, const wchar_t* key, const char* def) {
    wchar_t buf[256];
    std::wstring wdef(def, def + strlen(def));
    GetPrivateProfileStringW(L"host", key, wdef.c_str(), buf, 256, path.c_str());
    std::string out;
    for (wchar_t* p = buf; *p; p++) out += (*p < 128) ? (char)*p : '?';
    return out;
}

// ---- chaves guardadas com o DPAPI do Windows ----
// As chaves (do QR code e de cada celular) ficam cifradas no config.ini com a conta do Windows:
// copiado para outro PC ou outra conta (backup, pen drive, nuvem), o arquivo não serve para nada.
static std::string protectKey(const std::string& hex) {
    DATA_BLOB in{(DWORD)hex.size(), (BYTE*)hex.data()}, out{};
    if (!CryptProtectData(&in, L"Base Gamer", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return hex;
    std::string r = "dp1:" + toHex(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return r;
}

// Devolve a chave em hex. [wasPlain] = estava sem proteção (arquivo antigo: será regravado protegido).
static std::string unprotectKey(const std::string& stored, bool* wasPlain = nullptr) {
    if (stored.rfind("dp1:", 0) != 0) {
        if (wasPlain) *wasPlain = !stored.empty();
        return stored;
    }
    if (wasPlain) *wasPlain = false;
    std::string hex = stored.substr(4);
    std::vector<uint8_t> blob(hex.size() / 2);
    if (blob.empty() || !fromHex(hex, blob.data(), blob.size())) return "";
    DATA_BLOB in{(DWORD)blob.size(), blob.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return "";
    std::string r((const char*)out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return r;
}

static std::string readLong(const std::wstring& path, const wchar_t* section, const wchar_t* key) {
    std::vector<wchar_t> buf(4096);
    GetPrivateProfileStringW(section, key, L"", buf.data(), (DWORD)buf.size(), path.c_str());
    std::string out;
    for (wchar_t* p = buf.data(); *p; p++) out += (*p < 128) ? (char)*p : '?';
    return out;
}

static void writeStr(const std::wstring& path, const wchar_t* key, const std::string& v) {
    std::wstring w(v.begin(), v.end());
    WritePrivateProfileStringW(L"host", key, w.c_str(), path.c_str());
}

static std::string randomId() {
    unsigned char bytes[8];
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        for (int i = 0; i < 8; i++) bytes[i] = (unsigned char)(c.QuadPart >> (i * 8)) ^ (unsigned char)(GetTickCount() >> i);
    }
    char hex[17];
    for (int i = 0; i < 8; i++) std::snprintf(hex + i * 2, 3, "%02x", bytes[i]);
    return std::string(hex, 16);
}

static std::string computerName() {
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD len = MAX_COMPUTERNAME_LENGTH + 1;
    GetComputerNameW(name, &len);
    std::string out;
    for (DWORD i = 0; i < len; i++) out += (name[i] < 128) ? (char)name[i] : '?';
    return out.empty() ? "PC" : out;
}

Config loadConfig() {
    std::wstring p = configPath();
    Config c;
    c.monitor = readInt(p, L"monitor", -1);
    c.fps = readInt(p, L"fps", 120);
    c.bitrateMbps = readInt(p, L"bitrate", 30);
    c.codec = readStr(p, L"codec", "auto");
    c.encoder = readStr(p, L"encoder", "auto");
    c.port = readInt(p, L"port", 47800);
    c.startMinimized = readInt(p, L"start_minimized", 0) != 0;
    c.phoneOnlyAudio = readInt(p, L"phone_only_audio", 1) != 0;
    c.virtualAlways = readInt(p, L"virtual_always", 0) != 0;
    c.remoteEnabled = readInt(p, L"remote_enabled", 1) != 0;
    c.silentDevice = readStr(p, L"silent_device", "");
    c.hostId = readStr(p, L"id", "");
    c.hostName = readStr(p, L"name", "");
    bool plainKey = false;
    c.pairKey = unprotectKey(readLong(p, L"host", L"key"), &plainKey);
    bool changed = plainKey;
    if (c.hostId.size() != 16) { c.hostId = randomId(); changed = true; }
    if (c.hostName.empty()) { c.hostName = computerName(); changed = true; }
    if (c.pairKey.size() != 64) { c.pairKey = newPairKey(); changed = true; }
    if (c.fps < 10 || c.fps > 240) c.fps = 120;
    if (c.bitrateMbps < 2 || c.bitrateMbps > 150) c.bitrateMbps = 30;
    if (changed) saveConfig(c);
    return c;
}

void saveConfig(const Config& c) {
    std::wstring p = configPath();
    writeStr(p, L"monitor", std::to_string(c.monitor));
    writeStr(p, L"fps", std::to_string(c.fps));
    writeStr(p, L"bitrate", std::to_string(c.bitrateMbps));
    writeStr(p, L"codec", c.codec);
    writeStr(p, L"encoder", c.encoder);
    writeStr(p, L"port", std::to_string(c.port));
    writeStr(p, L"start_minimized", c.startMinimized ? "1" : "0");
    writeStr(p, L"phone_only_audio", c.phoneOnlyAudio ? "1" : "0");
    writeStr(p, L"virtual_always", c.virtualAlways ? "1" : "0");
    writeStr(p, L"remote_enabled", c.remoteEnabled ? "1" : "0");
    writeStr(p, L"silent_device", c.silentDevice);
    writeStr(p, L"id", c.hostId);
    writeStr(p, L"name", c.hostName);
    writeStr(p, L"key", protectKey(c.pairKey));
}

std::string newPairKey() {
    uint8_t k[KEY_SIZE];
    randomBytes(k, sizeof(k));
    return toHex(k, sizeof(k));
}

// ---- celulares autorizados: seção [devices], "id=chave|nome" ----
static std::atomic<unsigned> g_devVersion{1};
unsigned devicesVersion() { return g_devVersion.load(); }

static std::string narrow(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}
static std::wstring wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

static void writeDevice(const Device& d) {
    std::string clean;
    for (char c : d.name) clean += (c == '\n' || c == '\r' || c == '=') ? ' ' : c;
    WritePrivateProfileStringW(L"devices", wide(d.id).c_str(), wide(protectKey(d.keyHex) + "|" + clean).c_str(),
                               configPath().c_str());
}

std::vector<Device> loadDevices() {
    std::vector<Device> out;
    std::vector<Device> migrate;
    std::wstring p = configPath();
    std::vector<wchar_t> buf(32768);
    DWORD n = GetPrivateProfileSectionW(L"devices", buf.data(), (DWORD)buf.size(), p.c_str());
    for (const wchar_t* e = buf.data(); e < buf.data() + n && *e; e += wcslen(e) + 1) {
        std::string line = narrow(e);
        size_t eq = line.find('='), bar = line.find('|');
        if (eq == std::string::npos || bar == std::string::npos || bar < eq) continue;
        Device d;
        d.id = line.substr(0, eq);
        bool plain = false;
        d.keyHex = unprotectKey(line.substr(eq + 1, bar - eq - 1), &plain);
        d.name = line.substr(bar + 1);
        if (d.id.size() == 16 && d.keyHex.size() == 64) {
            out.push_back(d);
            if (plain) migrate.push_back(d);
        }
    }
    for (auto& d : migrate) writeDevice(d);  // arquivo antigo: grava as chaves protegidas
    return out;
}

bool findDevice(const std::string& id, Device& out) {
    for (auto& d : loadDevices())
        if (d.id == id) { out = d; return true; }
    return false;
}

void saveDevice(const Device& d) {
    writeDevice(d);
    g_devVersion++;
}

void removeDevice(const std::string& id) {
    WritePrivateProfileStringW(L"devices", wide(id).c_str(), nullptr, configPath().c_str());
    g_devVersion++;
}

static const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool isAutostartEnabled() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    bool exists = RegQueryValueExW(k, L"BaseGamer", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(k);
    return exists;
}

void setAutostart(bool enabled) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (enabled) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tray";
        RegSetValueExW(k, L"BaseGamer", 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, L"BaseGamer");
    }
    RegCloseKey(k);
}

}  // namespace bg
