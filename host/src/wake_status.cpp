#include "wake_status.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <shellapi.h>
#include <cwctype>
#include <vector>

namespace bg {

static std::wstring lowerW(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static std::wstring regStr(const wchar_t* name) {
    wchar_t buf[256] = {};
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", name, RRF_RT_REG_SZ, nullptr, buf,
                     &size) != ERROR_SUCCESS)
        return L"";
    return buf;
}

// Placa de rede com cabo, ligada e conectada (ignora VPNs e placas virtuais).
static std::wstring wiredNic() {
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buf(size);
    auto* addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_UNICAST;
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, addrs, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
        r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, addrs, &size);
    }
    if (r != NO_ERROR) return L"";
    static const wchar_t* virt[] = {L"virtual", L"vpn", L"radmin", L"hyper-v", L"vmware", L"tap-", L"tunnel",
                                    L"bluetooth", L"loopback", L"wan miniport", L"zerotier", L"tailscale"};
    for (auto* a = addrs; a; a = a->Next) {
        if (a->IfType != IF_TYPE_ETHERNET_CSMACD || a->OperStatus != IfOperStatusUp || a->PhysicalAddressLength != 6)
            continue;
        std::wstring d = lowerW(a->Description ? a->Description : L"");
        bool skip = false;
        for (auto* v : virt) if (d.find(v) != std::wstring::npos) skip = true;
        if (!skip) return a->Description;
    }
    return L"";
}

// Roda um programa escondido e devolve o que ele escreveu.
static std::wstring runCapture(const std::wstring& cmd) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return L"";
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring c = cmd;
    std::string out;
    if (CreateProcessW(nullptr, c.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(wr);
        wr = nullptr;
        char b[4096];
        DWORD n;
        while (ReadFile(rd, b, sizeof(b), &n, nullptr) && n > 0) out.append(b, n);
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    if (wr) CloseHandle(wr);
    CloseHandle(rd);
    int len = MultiByteToWideChar(CP_OEMCP, 0, out.data(), (int)out.size(), nullptr, 0);
    std::wstring w(len, L'\0');
    MultiByteToWideChar(CP_OEMCP, 0, out.data(), (int)out.size(), w.data(), len);
    return w;
}

WakeStatus readWakeStatus() {
    WakeStatus s;
    s.nic = wiredNic();
    s.boardMaker = regStr(L"BaseBoardManufacturer");
    s.boardModel = regStr(L"BaseBoardProduct");
    if (!s.nic.empty()) {
        std::wstring armed = lowerW(runCapture(L"powercfg /devicequery wake_armed"));
        s.armed = armed.find(lowerW(s.nic)) != std::wstring::npos;
    }
    return s;
}

bool prepareWake() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    dir = dir.substr(0, dir.find_last_of(L'\\'));
    std::wstring params = L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" + dir +
                          L"\\preparar-ligar-pelo-celular.ps1\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";  // pede permissão de administrador
    sei.lpFile = L"powershell.exe";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;
    WaitForSingleObject(sei.hProcess, 60000);
    CloseHandle(sei.hProcess);
    return true;
}

std::wstring biosGuide(const std::wstring& makerRaw) {
    std::wstring m = lowerW(makerRaw);
    if (m.find(L"micro-star") != std::wstring::npos || m.find(L"msi") != std::wstring::npos)
        return L"Placa-mãe MSI: reinicie o PC e aperte DELETE várias vezes. Aperte F7 (modo avançado).\n"
               L"- Settings > Advanced > Power Management Setup > ErP Ready: Disabled\n"
               L"- Settings > Advanced > Wake Up Event Setup > Wake Up Event By: BIOS e Resume By PCI-E Device: Enabled\n"
               L"Aperte F10 e confirme para salvar.";
    if (m.find(L"asus") != std::wstring::npos)
        return L"Placa-mãe ASUS: reinicie o PC e aperte DEL várias vezes. Aperte F7 (Advanced Mode).\n"
               L"- Advanced > APM Configuration > ErP Ready: Disabled\n"
               L"- Advanced > APM Configuration > Power On By PCI-E: Enabled\n"
               L"Aperte F10 e confirme para salvar.";
    if (m.find(L"gigabyte") != std::wstring::npos)
        return L"Placa-mãe Gigabyte: reinicie o PC e aperte DEL várias vezes.\n"
               L"- Settings > Platform Power > ErP: Disabled\n"
               L"- Settings > Platform Power (ou IO Ports) > Wake on LAN: Enabled\n"
               L"Aperte F10 e confirme para salvar.";
    if (m.find(L"asrock") != std::wstring::npos)
        return L"Placa-mãe ASRock: reinicie o PC e aperte F2 ou DEL várias vezes.\n"
               L"- Advanced > ACPI Configuration > PCIE Devices Power On: Enabled\n"
               L"- Se existir \"Deep Sleep\": Disabled\n"
               L"Aperte F10 e confirme para salvar.";
    return L"Reinicie o PC e entre na BIOS (normalmente DEL, F2 ou F10 enquanto liga). Procure e ative "
           L"\"Wake on LAN\", \"Power On By PCI-E\" ou \"Resume By PCI-E\"; desative \"ErP\" ou \"Deep Sleep\". "
           L"Salve (normalmente F10).";
}

}  // namespace bg
