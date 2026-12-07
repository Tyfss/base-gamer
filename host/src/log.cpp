#include "log.h"
#include <windows.h>
#include <shlobj.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>

namespace bg {

static std::mutex g_mutex;
static std::deque<std::string> g_lines;
static std::string g_partial;
static FILE* g_file = nullptr;
static std::atomic<unsigned> g_version{0};

void logInit() {
    // %APPDATA%\BaseGamer\log.txt — a pasta do programa (Arquivos de Programas) não aceita escrita.
    wchar_t appdata[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appdata))) return;
    std::wstring dir = std::wstring(appdata) + L"\\BaseGamer";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring path = dir + L"\\log.txt";
    // Guarda o registro da vez anterior (ex.: para saber por que o programa fechou).
    MoveFileExW(path.c_str(), (dir + L"\\log-anterior.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
    std::lock_guard<std::mutex> lock(g_mutex);
    g_file = _wfopen(path.c_str(), L"w");
}

void logf(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    SYSTEMTIME t;
    GetLocalTime(&t);
    std::lock_guard<std::mutex> lock(g_mutex);
    g_partial += buf;
    size_t pos;
    while ((pos = g_partial.find('\n')) != std::string::npos) {
        std::string line = g_partial.substr(0, pos);
        g_partial.erase(0, pos + 1);
        char stamp[16];
        std::snprintf(stamp, sizeof(stamp), "%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
        std::string full = std::string(stamp) + line;
        g_lines.push_back(full);
        while (g_lines.size() > 500) g_lines.pop_front();
        if (g_file) {
            std::fputs(full.c_str(), g_file);
            std::fputc('\n', g_file);
            std::fflush(g_file);
        }
        g_version++;
    }
}

std::vector<std::string> logTail(size_t maxLines) {
    std::lock_guard<std::mutex> lock(g_mutex);
    size_t start = g_lines.size() > maxLines ? g_lines.size() - maxLines : 0;
    return std::vector<std::string>(g_lines.begin() + start, g_lines.end());
}

unsigned logVersion() { return g_version.load(); }

}  // namespace bg
