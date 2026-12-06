#pragma once
// Captura da tela pela GPU (DXGI Desktop Duplication). A imagem nunca passa pela CPU.
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <string>
#include <vector>

namespace bg {

using Microsoft::WRL::ComPtr;

struct MonitorInfo {
    int index;            // índice usado no parâmetro --monitor
    int adapterIndex;
    int outputIndex;
    std::wstring adapterName;
    std::wstring deviceName;  // ex.: \\.\DISPLAY1
    int width;
    int height;
    int left = 0;  // posição na área de trabalho do Windows (para o mouse)
    int top = 0;
    bool primary;
};

std::vector<MonitorInfo> listMonitors();

enum class CaptureResult { NewFrame, Timeout, Lost, Error };

class DesktopCapture {
public:
    bool init(const MonitorInfo& monitor);
    // Espera até timeoutMs por um frame novo. Se houver, ele é copiado para lastFrame().
    // presentTimeUs recebe o momento em que o frame apareceu na tela (relógio do PC).
    CaptureResult acquire(unsigned timeoutMs, uint64_t& presentTimeUs);
    bool reinitDuplication();

    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }
    ID3D11Texture2D* lastFrame() const { return lastFrame_.Get(); }
    int width() const { return width_; }
    // Placa de vídeo da tela capturada: 0x1002 = AMD, 0x10DE = NVIDIA, 0x8086 = Intel.
    unsigned vendorId() const { return vendorId_; }
    const std::wstring& gpuName() const { return gpuName_; }
    const std::wstring& deviceName() const { return deviceName_; }
    int height() const { return height_; }

private:
    ComPtr<IDXGIAdapter1> adapter_;
    ComPtr<IDXGIOutput1> output_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGIOutputDuplication> dup_;
    ComPtr<ID3D11Texture2D> lastFrame_;
    unsigned vendorId_ = 0;
    std::wstring gpuName_;
    std::wstring deviceName_;
    int width_ = 0;
    int height_ = 0;
};

}  // namespace bg
