#pragma once
// Encoder H.264 por hardware das placas AMD (AMF). Recebe texturas da GPU e devolve H.264 (Annex-B).
#include <d3d11.h>
#include <cstdint>
#include <vector>
#include "encoder.h"
#include "core/Factory.h"
#include "components/VideoEncoderVCE.h"
#include "components/VideoEncoderHEVC.h"

namespace bg {

class AmfEncoder : public VideoEncoder {
public:
    ~AmfEncoder() override;
    bool init(ID3D11Device* device, ID3D11DeviceContext* context, const EncoderSettings& s) override;
    // Codifica a textura (BGRA, mesmo tamanho do init). Retorna false em erro.
    // out recebe o frame H.264; isKeyframe indica se é IDR.
    bool encode(ID3D11Texture2D* frame, bool forceKeyframe, std::vector<uint8_t>& out, bool& isKeyframe) override;
    void shutdown() override;
    // Muda o bitrate durante o jogo (qualidade adaptativa).
    bool setBitrate(double mbps) override;
    Codec codec() const override { return settings_.codec; }
    bool isOpen() const override { return encoder_ != nullptr; }
    const char* name() const override { return "AMD AMF"; }

private:
    HMODULE dll_ = nullptr;
    amf::AMFFactory* factory_ = nullptr;
    amf::AMFContextPtr context_;
    amf::AMFComponentPtr encoder_;
    ID3D11DeviceContext* d3dContext_ = nullptr;
    EncoderSettings settings_;
    int64_t frameCount_ = 0;
};

}  // namespace bg
