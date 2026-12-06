#pragma once
// Encoder pelo Media Foundation do Windows: usa o encoder da própria placa de vídeo
// (NVIDIA NVENC, Intel Quick Sync, AMD) ou, sem nenhum, o encoder do Windows pelo processador.
#include <d3d11.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <map>
#include <string>
#include "encoder.h"

#include <icodecapi.h>

namespace bg {

using Microsoft::WRL::ComPtr;

class MfEncoder : public VideoEncoder {
public:
    // software = true: encoder do Windows pelo processador (reserva para PCs sem encoder na placa).
    explicit MfEncoder(bool software) : software_(software) {}
    ~MfEncoder() override { shutdown(); }
    bool init(ID3D11Device* device, ID3D11DeviceContext* context, const EncoderSettings& s) override;
    bool encode(ID3D11Texture2D* frame, bool forceKeyframe, std::vector<uint8_t>& out, bool& isKeyframe) override;
    void shutdown() override;
    bool setBitrate(double mbps) override;
    Codec codec() const override { return settings_.codec; }
    bool isOpen() const override { return mft_ != nullptr; }
    const char* name() const override { return name_.c_str(); }

private:
    bool setupConverter(int inW, int inH);
    bool convert(ID3D11Texture2D* frame, ID3D11Texture2D*& nv12);
    bool makeSample(ID3D11Texture2D* nv12, ComPtr<IMFSample>& sample);
    // Pega um quadro pronto do encoder (se houver). got = true se veio algo.
    bool pullOutput(std::vector<uint8_t>& out, bool& isKey, bool& got);
    void setUInt(const GUID& api, uint32_t v);
    void setBool(const GUID& api, bool v);

    bool software_;
    std::string name_ = "Media Foundation";
    EncoderSettings settings_;
    int outW_ = 0, outH_ = 0;
    ComPtr<ID3D11Device> dev_;
    ID3D11DeviceContext* ctx_ = nullptr;

    // Conversão BGRA -> NV12 (e redução de tamanho no modo processador) pela própria placa.
    ComPtr<ID3D11VideoDevice> vdev_;
    ComPtr<ID3D11VideoContext> vctx_;
    ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    ComPtr<ID3D11VideoProcessor> vp_;
    static constexpr int POOL = 4;
    ComPtr<ID3D11Texture2D> nv12_[POOL];
    ComPtr<ID3D11VideoProcessorOutputView> outView_[POOL];
    int poolIdx_ = 0;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11VideoProcessorInputView>> inViews_;
    ComPtr<ID3D11Texture2D> staging_;  // modo processador: cópia para a memória

    ComPtr<IMFTransform> mft_;
    ComPtr<IMFMediaEventGenerator> events_;
    ComPtr<ICodecAPI> api_;
    ComPtr<IMFDXGIDeviceManager> devMgr_;
    bool async_ = false;
    bool providesSamples_ = false;
    DWORD outBufSize_ = 0;
    int needInput_ = 0;  // pedidos de quadro do encoder ainda não atendidos (modo assíncrono)
    int64_t frame_ = 0;
    std::vector<uint8_t> seqHeader_;  // SPS/PPS(/VPS), colocados antes do keyframe se o encoder não puser
    bool comInit_ = false;
};

}  // namespace bg
