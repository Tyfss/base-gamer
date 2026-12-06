#include "capture.h"
#include "log.h"
#include "clock.h"
#include <cstdio>

namespace bg {

std::vector<MonitorInfo> listMonitors() {
    std::vector<MonitorInfo> result;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)factory.GetAddressOf()))) return result;

    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; a++) {
        DXGI_ADAPTER_DESC1 ad{};
        adapter->GetDesc1(&ad);
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; o++) {
            DXGI_OUTPUT_DESC od{};
            output->GetDesc(&od);
            if (!od.AttachedToDesktop) continue;
            MonitorInfo m;
            m.index = (int)result.size();
            m.adapterIndex = (int)a;
            m.outputIndex = (int)o;
            m.adapterName = ad.Description;
            m.deviceName = od.DeviceName;
            m.width = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
            m.height = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
            m.left = od.DesktopCoordinates.left;
            m.top = od.DesktopCoordinates.top;
            m.primary = od.DesktopCoordinates.left == 0 && od.DesktopCoordinates.top == 0;
            result.push_back(m);
        }
    }
    return result;
}

bool DesktopCapture::init(const MonitorInfo& monitor) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)factory.GetAddressOf()))) return false;
    if (FAILED(factory->EnumAdapters1(monitor.adapterIndex, adapter_.ReleaseAndGetAddressOf()))) return false;

    ComPtr<IDXGIOutput> output;
    if (FAILED(adapter_->EnumOutputs(monitor.outputIndex, output.GetAddressOf()))) return false;
    if (FAILED(output.As(&output_))) return false;

    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL got;
    // VIDEO_SUPPORT: deixa os encoders do Windows (NVIDIA/Intel) usarem a mesma placa.
    HRESULT hr = D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels, 2,
                                   D3D11_SDK_VERSION, device_.GetAddressOf(), &got, context_.GetAddressOf());
    if (FAILED(hr))
        hr = D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               levels, 2, D3D11_SDK_VERSION, device_.ReleaseAndGetAddressOf(), &got,
                               context_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
        logf("[captura] Falha ao criar dispositivo D3D11 (0x%08lx)\n", (unsigned long)hr);
        return false;
    }
    // O encoder AMF usa o mesmo dispositivo em outra thread interna.
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(device_.As(&mt))) mt->SetMultithreadProtected(TRUE);

    DXGI_ADAPTER_DESC1 ad{};
    if (SUCCEEDED(adapter_->GetDesc1(&ad))) {
        vendorId_ = ad.VendorId;
        gpuName_ = ad.Description;
    }
    width_ = monitor.width;
    height_ = monitor.height;
    deviceName_ = monitor.deviceName;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width_;
    td.Height = height_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, lastFrame_.GetAddressOf()))) return false;

    return reinitDuplication();
}

bool DesktopCapture::reinitDuplication() {
    dup_.Reset();
    HRESULT hr = E_FAIL;
    // DuplicateOutput1 permite pedir BGRA mesmo com HDR ligado.
    ComPtr<IDXGIOutput5> out5;
    if (SUCCEEDED(output_.As(&out5))) {
        DXGI_FORMAT formats[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
        hr = out5->DuplicateOutput1(device_.Get(), 0, 1, formats, dup_.GetAddressOf());
    }
    if (FAILED(hr)) hr = output_->DuplicateOutput(device_.Get(), dup_.GetAddressOf());
    if (FAILED(hr)) {
        logf("[captura] Falha ao iniciar a captura da tela (0x%08lx).\n", (unsigned long)hr);
        return false;
    }
    DXGI_OUTDUPL_DESC dd{};
    dup_->GetDesc(&dd);
    if ((int)dd.ModeDesc.Width != width_ || (int)dd.ModeDesc.Height != height_) {
        logf("[captura] A resolucao da tela mudou (%ux%u).\n", dd.ModeDesc.Width, dd.ModeDesc.Height);
        return false;
    }
    return true;
}

CaptureResult DesktopCapture::acquire(unsigned timeoutMs, uint64_t& presentTimeUs) {
    if (!dup_) return CaptureResult::Lost;
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> res;
    HRESULT hr = dup_->AcquireNextFrame(timeoutMs, &info, res.GetAddressOf());
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return CaptureResult::Timeout;
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        dup_.Reset();
        return CaptureResult::Lost;
    }
    if (FAILED(hr)) return CaptureResult::Error;

    bool hasImage = info.LastPresentTime.QuadPart != 0;  // 0 = só o mouse mexeu
    if (hasImage) {
        ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(res.As(&tex))) context_->CopyResource(lastFrame_.Get(), tex.Get());
        presentTimeUs = qpcToUs(info.LastPresentTime.QuadPart);
    }
    dup_->ReleaseFrame();
    return hasImage ? CaptureResult::NewFrame : CaptureResult::Timeout;
}

}  // namespace bg
