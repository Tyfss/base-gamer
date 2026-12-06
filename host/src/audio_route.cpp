#include "audio_route.h"
#include <windows.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <shlobj.h>
#include <wrl/client.h>
#include "log.h"
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace bg {

// Interface do Windows (não documentada, mas estável desde o Windows 7 e usada por vários programas
// de troca de áudio) para mudar a saída de som padrão.
MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfig : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, void*, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};
static const CLSID CLSID_PolicyConfigClient = {
    0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
static const IID IID_IPolicyConfig = {0xf8679f50, 0x850a, 0x41cf, {0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8}};

namespace {

struct ComScope {
    bool ok;
    ComScope() { ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ComScope() { if (ok) CoUninitialize(); }
};

std::wstring defaultId(IMMDeviceEnumerator* en) {
    ComPtr<IMMDevice> d;
    if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, d.GetAddressOf()))) return L"";
    LPWSTR id = nullptr;
    std::wstring r;
    if (SUCCEEDED(d->GetId(&id)) && id) { r = id; CoTaskMemFree(id); }
    return r;
}

bool setDefault(const std::wstring& id) {
    ComPtr<IPolicyConfig> pc;
    if (FAILED(CoCreateInstance(CLSID_PolicyConfigClient, nullptr, CLSCTX_ALL, IID_IPolicyConfig,
                                (void**)pc.GetAddressOf())))
        return false;
    bool ok = SUCCEEDED(pc->SetDefaultEndpoint(id.c_str(), eConsole));
    pc->SetDefaultEndpoint(id.c_str(), eMultimedia);
    pc->SetDefaultEndpoint(id.c_str(), eCommunications);
    return ok;
}

std::wstring lower(std::wstring s) {
    CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

// Arquivo que lembra a saída original enquanto o som está desviado (para desfazer depois de um travamento).
std::wstring stateFile() {
    wchar_t buf[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, buf))) return L"";
    return std::wstring(buf) + L"\\BaseGamer\\som-original.txt";
}

void writeState(const std::wstring& id) {
    std::wstring f = stateFile();
    if (f.empty()) return;
    if (id.empty()) { DeleteFileW(f.c_str()); return; }
    HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD put;
    WriteFile(h, id.data(), (DWORD)(id.size() * sizeof(wchar_t)), &put, nullptr);
    CloseHandle(h);
}

std::wstring readState() {
    std::wstring f = stateFile();
    HANDLE h = CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    static wchar_t buf[4096];
    std::memset(buf, 0, sizeof(buf));
    DWORD got = 0;
    ReadFile(h, buf, sizeof(buf) - sizeof(wchar_t), &got, nullptr);
    CloseHandle(h);
    return std::wstring(buf, got / sizeof(wchar_t));
}

}  // namespace

std::vector<AudioDevice> listOutputDevices() {
    std::vector<AudioDevice> out;
    ComScope com;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                (void**)en.GetAddressOf())))
        return out;
    std::wstring def = defaultId(en.Get());
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, col.GetAddressOf()))) return out;
    UINT n = 0;
    col->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        ComPtr<IMMDevice> d;
        if (FAILED(col->Item(i, d.GetAddressOf()))) continue;
        AudioDevice a;
        LPWSTR id = nullptr;
        if (SUCCEEDED(d->GetId(&id)) && id) { a.id = id; CoTaskMemFree(id); }
        ComPtr<IPropertyStore> ps;
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, ps.GetAddressOf()))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) a.name = v.pwszVal;
            PropVariantClear(&v);
        }
        a.isDefault = a.id == def;
        out.push_back(a);
    }
    return out;
}

std::wstring pickSilentDevice(const std::wstring& preferred) {
    auto devs = listOutputDevices();
    if (!preferred.empty())
        for (auto& d : devs)
            if (d.id == preferred) return d.id;
    // 1º saída virtual (sempre existe, mesmo com o monitor desligado). Dentro delas, a de 2 canais primeiro
    // ("CABLE Input"; a "CABLE In 16ch" também funciona, mas captura 16 canais à toa).
    // 2º saída de monitor (HDMI/DisplayPort da placa de vídeo) — some quando o monitor desliga ou dorme.
    static const wchar_t* virtualNames[] = {L"cable input", L"virtual audio", L"virtual speaker", L"steam streaming",
                                            L"vb-audio"};
    for (const wchar_t* want : virtualNames)
        for (auto& d : devs)
            if (lower(d.name).find(want) != std::wstring::npos) return d.id;
    for (auto& d : devs) {
        std::wstring n = lower(d.name);
        if (d.isDefault) continue;
        if (n.find(L"hdmi") != std::wstring::npos || n.find(L"displayport") != std::wstring::npos ||
            n.find(L"amd high definition") != std::wstring::npos || n.find(L"nvidia high definition") != std::wstring::npos ||
            n.find(L"intel(r) display") != std::wstring::npos)
            return d.id;
    }
    return L"";
}

namespace {

std::wstring roleDefault(IMMDeviceEnumerator* en, ERole role) {
    ComPtr<IMMDevice> d;
    if (FAILED(en->GetDefaultAudioEndpoint(eRender, role, d.GetAddressOf()))) return L"";
    LPWSTR id = nullptr;
    std::wstring r;
    if (SUCCEEDED(d->GetId(&id)) && id) { r = id; CoTaskMemFree(id); }
    return r;
}

bool setMute(IMMDeviceEnumerator* en, const std::wstring& id, bool mute, bool* wasMuted = nullptr) {
    ComPtr<IMMDevice> d;
    if (FAILED(en->GetDevice(id.c_str(), d.GetAddressOf()))) return false;
    ComPtr<IAudioEndpointVolume> vol;
    if (FAILED(d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)vol.GetAddressOf()))) return false;
    if (wasMuted) {
        BOOL m = FALSE;
        vol->GetMute(&m);
        *wasMuted = m != FALSE;
    }
    return SUCCEEDED(vol->SetMute(mute ? TRUE : FALSE, nullptr));
}

// Estado salvo: 1ª linha = saída de antes; demais = saídas que o Base Gamer deixou mudas.
std::wstring joinState(const std::wstring& prev, const std::vector<std::wstring>& muted) {
    std::wstring s = prev;
    for (auto& m : muted) s += L"\n" + m;
    return s;
}

std::vector<std::wstring> splitLines(const std::wstring& s) {
    std::vector<std::wstring> out;
    size_t a = 0;
    while (a <= s.size()) {
        size_t b = s.find(L'\n', a);
        if (b == std::wstring::npos) b = s.size();
        out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

}  // namespace

bool PhoneOnlyAudio::enable(const std::wstring& deviceId) {
    if (deviceId.empty()) return false;
    ComScope com;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                (void**)en.GetAddressOf())))
        return false;
    std::wstring cur = roleDefault(en.Get(), eConsole);
    std::wstring media = roleDefault(en.Get(), eMultimedia);
    // A saída silenciosa em 100% e sem mudo: o volume que vale é o do celular.
    setMute(en.Get(), deviceId, false);
    {
        ComPtr<IMMDevice> d;
        ComPtr<IAudioEndpointVolume> vol;
        if (SUCCEEDED(en->GetDevice(deviceId.c_str(), d.GetAddressOf())) &&
            SUCCEEDED(d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)vol.GetAddressOf())))
            vol->SetMasterVolumeLevelScalar(1.0f, nullptr);
    }
    // Troca a saída principal em todos os "papéis" (jogos, música, chamadas).
    if ((cur != deviceId || media != deviceId) && !setDefault(deviceId)) {
        logf("[som] Nao consegui trocar a saida de som do Windows\n");
        return false;
    }
    // Para onde voltar depois: a saída de antes (se já era a silenciosa, a primeira caixa de som de verdade).
    std::wstring prev = cur != deviceId ? cur : (media != deviceId ? media : L"");
    // Programas que não acompanham a troca (ex.: Spotify já tocando, alguns jogos) continuariam nas caixas:
    // deixa mudas as outras saídas enquanto o celular joga.
    muted_.clear();
    for (auto& d : listOutputDevices()) {
        if (d.id == deviceId) continue;
        bool was = false;
        if (setMute(en.Get(), d.id, true, &was) && !was) muted_.push_back(d.id);
    }
    previous_ = prev.empty() ? deviceId : prev;  // não vazio = ativo
    writeState(joinState(previous_, muted_));
    logf("[som] Som so no celular: o PC fica mudo enquanto voce joga (%d caixa(s) de som silenciada(s))\n",
         (int)muted_.size());
    return true;
}

void PhoneOnlyAudio::restore() {
    if (previous_.empty()) return;
    ComScope com;
    ComPtr<IMMDeviceEnumerator> en;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   (void**)en.GetAddressOf())))
        for (auto& id : muted_) setMute(en.Get(), id, false);
    muted_.clear();
    setDefault(previous_);
    logf("[som] Som do PC de volta\n");
    previous_.clear();
    writeState(L"");
}

void PhoneOnlyAudio::restoreAfterCrash() {
    std::wstring st = readState();
    if (st.empty()) return;
    auto lines = splitLines(st);
    ComScope com;
    ComPtr<IMMDeviceEnumerator> en;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   (void**)en.GetAddressOf())))
        for (size_t i = 1; i < lines.size(); i++)
            if (!lines[i].empty()) setMute(en.Get(), lines[i], false);
    if (!lines[0].empty()) setDefault(lines[0]);
    writeState(L"");
    logf("[som] Saida de som restaurada (o programa tinha fechado com o som desviado)\n");
}

}  // namespace bg
