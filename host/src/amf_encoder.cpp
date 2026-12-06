#include "amf_encoder.h"
#include "log.h"
#include <cstdio>
#include <windows.h>

namespace bg {

#define AMF_CHECK(call, what)                                                         \
    do {                                                                              \
        AMF_RESULT r_ = (call);                                                       \
        if (r_ != AMF_OK) {                                                           \
            logf("[encoder] %s falhou (codigo AMF %d)\n", what, (int)r_);      \
            return false;                                                             \
        }                                                                             \
    } while (0)

// Propriedades opcionais: se o driver não aceitar, só avisamos e seguimos.
static void trySet(amf::AMFComponent* c, const wchar_t* name, amf_int64 v) {
    if (c->SetProperty(name, v) != AMF_OK) logf("[encoder] aviso: propriedade %ls nao suportada\n", name);
}
static void trySetBool(amf::AMFComponent* c, const wchar_t* name, bool v) {
    if (c->SetProperty(name, v) != AMF_OK) logf("[encoder] aviso: propriedade %ls nao suportada\n", name);
}

// Nomes das propriedades: o H.264 e o HEVC do AMF usam nomes diferentes para a mesma coisa.
struct Props {
    const wchar_t *component, *usage, *frameSize, *frameRate, *profile, *preset, *lowLatency, *rcMethod,
        *target, *peak, *vbv, *filler, *query, *forceType, *outputType;
    amf_int64 usageUll, profileMain, presetSpeed, rcCbr, typeIdr, outIdr;
};
static const Props H264_PROPS = {
    AMFVideoEncoderVCE_AVC, AMF_VIDEO_ENCODER_USAGE, AMF_VIDEO_ENCODER_FRAMESIZE, AMF_VIDEO_ENCODER_FRAMERATE,
    AMF_VIDEO_ENCODER_PROFILE, AMF_VIDEO_ENCODER_QUALITY_PRESET, AMF_VIDEO_ENCODER_LOWLATENCY_MODE,
    AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, AMF_VIDEO_ENCODER_TARGET_BITRATE, AMF_VIDEO_ENCODER_PEAK_BITRATE,
    AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, AMF_VIDEO_ENCODER_QUERY_TIMEOUT,
    AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE, AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE,
    AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY, AMF_VIDEO_ENCODER_PROFILE_HIGH, AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED,
    AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR, AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR,
    AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR};
static const Props HEVC_PROPS = {
    AMFVideoEncoder_HEVC, AMF_VIDEO_ENCODER_HEVC_USAGE, AMF_VIDEO_ENCODER_HEVC_FRAMESIZE,
    AMF_VIDEO_ENCODER_HEVC_FRAMERATE, AMF_VIDEO_ENCODER_HEVC_PROFILE, AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET,
    AMF_VIDEO_ENCODER_HEVC_LOWLATENCY_MODE, AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
    AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE,
    AMF_VIDEO_ENCODER_HEVC_VBV_BUFFER_SIZE, AMF_VIDEO_ENCODER_HEVC_FILLER_DATA_ENABLE,
    AMF_VIDEO_ENCODER_HEVC_QUERY_TIMEOUT, AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
    AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE,
    AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY, AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN,
    AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED, AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CBR,
    AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR, AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_IDR};
static const Props& propsFor(Codec c) { return c == Codec::HEVC ? HEVC_PROPS : H264_PROPS; }

AmfEncoder::~AmfEncoder() { shutdown(); }

bool AmfEncoder::init(ID3D11Device* device, ID3D11DeviceContext* context, const EncoderSettings& s) {
    settings_ = s;
    d3dContext_ = context;
    const Props& P = propsFor(s.codec);

    if (!factory_) {
        if (!dll_) dll_ = LoadLibraryW(AMF_DLL_NAME);
        if (!dll_) {
            logf("[encoder] amfrt64.dll nao encontrada. Este PC precisa de placa AMD com driver atualizado.\n");
            return false;
        }
        auto queryVersion = (AMFQueryVersion_Fn)GetProcAddress(dll_, AMF_QUERY_VERSION_FUNCTION_NAME);
        auto initFn = (AMFInit_Fn)GetProcAddress(dll_, AMF_INIT_FUNCTION_NAME);
        if (!initFn) {
            logf("[encoder] amfrt64.dll invalida.\n");
            return false;
        }
        amf_uint64 runtimeVersion = AMF_FULL_VERSION;
        if (queryVersion) queryVersion(&runtimeVersion);
        amf_uint64 useVersion = runtimeVersion < AMF_FULL_VERSION ? runtimeVersion : AMF_FULL_VERSION;
        AMF_CHECK(initFn(useVersion, &factory_), "AMFInit");
    }

    AMF_CHECK(factory_->CreateContext(&context_), "CreateContext");
    AMF_CHECK(context_->InitDX11(device), "InitDX11");
    AMF_CHECK(factory_->CreateComponent(context_, P.component, &encoder_), "CreateComponent");

    // USAGE precisa vir primeiro: ele define todos os padrões. Ultra low latency = feito para streaming de jogos.
    AMF_CHECK(encoder_->SetProperty(P.usage, P.usageUll), "USAGE");
    AMF_CHECK(encoder_->SetProperty(P.frameSize, ::AMFConstructSize(s.width, s.height)), "FRAMESIZE");
    AMF_CHECK(encoder_->SetProperty(P.frameRate, ::AMFConstructRate(s.fps, 1)), "FRAMERATE");

    amf_int64 bitrate = (amf_int64)s.bitrateMbps * 1000000;
    trySet(encoder_, P.profile, P.profileMain);
    trySet(encoder_, P.preset, P.presetSpeed);
    if (s.codec == Codec::H264) trySet(encoder_, AMF_VIDEO_ENCODER_B_PIC_PATTERN, 0);  // HEVC do AMF não usa B-frames
    trySetBool(encoder_, P.lowLatency, true);
    trySet(encoder_, P.rcMethod, P.rcCbr);
    trySet(encoder_, P.target, bitrate);
    trySet(encoder_, P.peak, bitrate);
    trySet(encoder_, P.vbv, bitrate / s.fps);  // buffer de 1 frame: quadros pequenos e regulares
    trySetBool(encoder_, P.filler, false);
    if (s.codec == Codec::H264) trySet(encoder_, AMF_VIDEO_ENCODER_IDR_PERIOD, (amf_int64)s.fps * 10);
    else trySet(encoder_, AMF_VIDEO_ENCODER_HEVC_GOP_SIZE, (amf_int64)s.fps * 10);
    trySet(encoder_, P.query, 50);

    AMF_CHECK(encoder_->Init(amf::AMF_SURFACE_BGRA, s.width, s.height), "Init do encoder");
    logf("[encoder] AMD AMF %s pronto: %dx%d @ %d fps, %d Mbps\n", codecName(s.codec), s.width, s.height,
                s.fps, s.bitrateMbps);
    return true;
}

bool AmfEncoder::encode(ID3D11Texture2D* frame, bool forceKeyframe, std::vector<uint8_t>& out, bool& isKeyframe) {
    out.clear();
    isKeyframe = false;

    // Uma superfície nova por frame (o AMF reaproveita a memória internamente),
    // assim o encoder pode trabalhar nela enquanto a próxima captura acontece.
    amf::AMFSurfacePtr surface;
    AMF_CHECK(context_->AllocSurface(amf::AMF_MEMORY_DX11, amf::AMF_SURFACE_BGRA, settings_.width, settings_.height,
                                     &surface),
              "AllocSurface");
    auto* target = (ID3D11Texture2D*)surface->GetPlaneAt(0)->GetNative();
    d3dContext_->CopyResource(target, frame);

    surface->SetPts(frameCount_ * 10000000LL / settings_.fps);  // unidade AMF = 100 ns
    frameCount_++;
    const Props& P = propsFor(settings_.codec);
    if (forceKeyframe) {
        surface->SetProperty(P.forceType, P.typeIdr);
        if (settings_.codec == Codec::H264) {
            surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
            surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
        } else {
            surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true);  // VPS + SPS + PPS
        }
    }

    AMF_RESULT r = encoder_->SubmitInput(surface);
    if (r == AMF_INPUT_FULL) {
        // Fila cheia: esvazia uma saída e tenta de novo.
        amf::AMFDataPtr dummy;
        encoder_->QueryOutput(&dummy);
        r = encoder_->SubmitInput(surface);
    }
    if (r != AMF_OK) {
        logf("[encoder] SubmitInput falhou (%d)\n", (int)r);
        return false;
    }

    // Em modo ultra low latency sai exatamente 1 frame para cada frame que entra.
    for (int tries = 0; tries < 100; tries++) {
        amf::AMFDataPtr data;
        r = encoder_->QueryOutput(&data);
        if (r == AMF_OK && data) {
            amf::AMFBufferPtr buffer(data);
            if (!buffer) return false;
            auto* bytes = (const uint8_t*)buffer->GetNative();
            out.assign(bytes, bytes + buffer->GetSize());
            amf_int64 type = 0;
            if (buffer->GetProperty(P.outputType, &type) == AMF_OK) isKeyframe = type == P.outIdr;
            return true;
        }
        if (r != AMF_REPEAT && r != AMF_OK) {
            logf("[encoder] QueryOutput falhou (%d)\n", (int)r);
            return false;
        }
        Sleep(1);
    }
    logf("[encoder] tempo esgotado esperando o frame codificado\n");
    return true;  // frame perdido, segue em frente
}

bool AmfEncoder::setBitrate(double mbps) {
    if (!encoder_) return false;
    const Props& P = propsFor(settings_.codec);
    amf_int64 bitrate = (amf_int64)(mbps * 1000000.0);
    bool ok = encoder_->SetProperty(P.target, bitrate) == AMF_OK;
    encoder_->SetProperty(P.peak, bitrate);
    encoder_->SetProperty(P.vbv, bitrate / settings_.fps);
    settings_.bitrateMbps = (int)(mbps + 0.5);
    return ok;
}

void AmfEncoder::shutdown() {
    if (encoder_) {
        encoder_->Terminate();
        encoder_ = nullptr;
    }
    if (context_) {
        context_->Terminate();
        context_ = nullptr;
    }
    // factory_ e a DLL continuam carregados para poder reabrir (ex.: trocar H.264 <-> HEVC).
    // A DLL fica carregada até o processo terminar (descarregar cedo causa crashes em alguns drivers).
}

}  // namespace bg
