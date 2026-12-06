#pragma once
// Interface comum dos encoders de vídeo. Cada placa tem o seu:
//  - AMD: AMF (amf_encoder.cpp) — o mais rápido nas placas AMD;
//  - NVIDIA e Intel (e AMD como reserva): Media Foundation do Windows, que usa o encoder da própria placa
//    (NVENC na NVIDIA, Quick Sync na Intel) — mf_encoder.cpp;
//  - Sem encoder na placa: Media Foundation pelo processador (mais lento, em 720p).
#include <d3d11.h>
#include <cstdint>
#include <vector>

namespace bg {

enum class Codec { H264, HEVC };
inline const char* codecName(Codec c) { return c == Codec::HEVC ? "HEVC (H.265)" : "H.264"; }

struct EncoderSettings {
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int bitrateMbps = 20;
    Codec codec = Codec::H264;
};

class VideoEncoder {
public:
    virtual ~VideoEncoder() = default;
    virtual bool init(ID3D11Device* device, ID3D11DeviceContext* context, const EncoderSettings& s) = 0;
    // Codifica a textura (BGRA). out recebe o quadro (Annex-B). out pode vir vazio: o encoder ainda
    // não devolveu nada (alguns seguram 1 quadro no começo) — nesse caso não há o que enviar.
    virtual bool encode(ID3D11Texture2D* frame, bool forceKeyframe, std::vector<uint8_t>& out, bool& isKeyframe) = 0;
    virtual void shutdown() = 0;
    virtual bool setBitrate(double mbps) = 0;
    virtual Codec codec() const = 0;
    virtual bool isOpen() const = 0;
    // Nome para o log/resumo, ex.: "AMD AMF" ou "NVIDIA NVENC (Media Foundation)".
    virtual const char* name() const = 0;
};

}  // namespace bg
