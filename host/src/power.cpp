#include "power.h"
#include "log.h"
#include <windows.h>
#include <powrprof.h>
#include <thread>

namespace bg {

static bool enableShutdownPrivilege() {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bool ok = LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid) &&
              AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    return ok;
}

void powerAction(const std::string& action) {
    if (action != "suspender" && action != "desligar" && action != "reiniciar") return;
    logf("[energia] Pedido do celular: %s o PC\n", action.c_str());
    std::thread([action] {
        Sleep(2000);
        if (!enableShutdownPrivilege()) logf("[energia] Sem permissao para desligar/suspender (%lu)\n", GetLastError());
        BOOL ok;
        if (action == "suspender") {
            ok = SetSuspendState(FALSE, FALSE, FALSE);
        } else {
            // "Forçar se travado": programas que não respondem não impedem; os que respondem fecham normalmente.
            UINT flags = (action == "desligar" ? EWX_POWEROFF : EWX_REBOOT) | EWX_FORCEIFHUNG;
            ok = ExitWindowsEx(flags, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED);
        }
        if (!ok) logf("[energia] O Windows nao deixou %s (%lu)\n", action.c_str(), GetLastError());
    }).detach();
}

}  // namespace bg
