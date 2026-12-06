#include <initguid.h>
#include "mf_encoder.h"
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <codecapi.h>
#include <icodecapi.h>
#include <dxgi.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include "clock.h"
#include "log.h"

namespace bg {

namespace {

std::atomic<int> g_mfUsers{0};

std::string narrow(const wchar_t* w) {
    std::string s;
    for (; w && *w; ++w) s += (*w < 128) ? (char)*w : '?';
    return s;
}

// Procura um NAL de parâmetros (SPS/VPS) no quadro em Annex-B.
bool hasParameterSets(const std::vector<uint8_t>& d, size_t from, bool hevc) {
    for (size_t i = from; i + 4 < d.size(); i++) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            uint8_t b = d[i + 3];
            if (!hevc && (b & 0x1F) == 7) return true;
            if (hevc) {
                int t = (b >> 1) & 0x3F;
                if (t == 32 || t == 33) return true;
            }
            i += 2;
        }
    }
    return false;
}

}  // namespace

void MfEncoder::setUInt(const GUID& api, uint32_t v) {
    if (!api_) return;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = v;
    api_->SetValue(&api, &var);
}

void MfEncoder::setBool(const GUID& api, bool v) {
    if (!api_) return;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_BOOL;
    var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    api_->SetValue(&api, &var);
}

bool MfEncoder::setupConverter(int inW, int inH) {
    if (FAILED(dev_.As(&vdev_))) return false;
    ComPtr<ID3D11DeviceContext> c(ctx_);
    if (FAILED(c.As(&vctx_))) return false;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = inW;
    cd.InputHeight = inH;
    cd.OutputWidth = outW_;
    cd.OutputHeight = outH_;
    cd.InputFrameRate = {(UINT)settings_.fps, 1};
    cd.OutputFrameRate = {(UINT)settings_.fps, 1};
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    if (FAILED(vdev_->CreateVideoProcessorEnumerator(&cd, vpEnum_.GetAddressOf()))) return false;
    if (FAILED(vdev_->CreateVideoProcessor(vpEnum_.Get(), 0, vp_.GetAddressOf()))) return false;

    // Cores: entrada RGB completa -> saída YUV BT.709 "TV" (16-235), o padrão do vídeo HD.
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{};
    in.RGB_Range = 0;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE out{};
    out.RGB_Range = 1;
    out.YCbCr_Matrix = 1;
    out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    vctx_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &in);
    vctx_->VideoProcessorSetOutputColorSpace(vp_.Get(), &out);
    vctx_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vctx_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = outW_;
    td.Height = outH_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    for (int i = 0; i < POOL; i++) {
        td.BindFlags = D3D11_BIND_RENDER_TARGET | (software_ ? 0 : D3D11_BIND_VIDEO_ENCODER);
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, nv12_[i].ReleaseAndGetAddressOf()))) {
            td.BindFlags = D3D11_BIND_RENDER_TARGET;
            if (FAILED(dev_->CreateTexture2D(&td, nullptr, nv12_[i].ReleaseAndGetAddressOf()))) return false;
        }
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{};
        ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(vdev_->CreateVideoProcessorOutputView(nv12_[i].Get(), vpEnum_.Get(), &ov,
                                                         outView_[i].ReleaseAndGetAddressOf())))
            return false;
    }
    if (software_) {
        td.BindFlags = 0;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, staging_.ReleaseAndGetAddressOf()))) return false;
    }
    return true;
}

bool MfEncoder::init(ID3D11Device* device, ID3D11DeviceContext* context, const EncoderSettings& s) {
    shutdown();
    settings_ = s;
    dev_ = device;
    ctx_ = context;
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    comInit_ = SUCCEEDED(co);
    if (g_mfUsers++ == 0) MFStartup(MF_VERSION, MFSTARTUP_LITE);

    // Tamanho: pela placa, o mesmo da tela. Pelo processador, no máximo 720p (senão fica pesado demais).
    outW_ = s.width & ~1;
    outH_ = s.height & ~1;
    if (software_ && outH_ > 720) {
        outW_ = (int)((int64_t)s.width * 720 / s.height) & ~1;
        outH_ = 720;
    }

    // Fabricante da placa onde a tela está (para escolher o encoder dela, se o PC tiver mais de uma).
    UINT vendor = 0;
    {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> ad;
        DXGI_ADAPTER_DESC ds{};
        if (SUCCEEDED(dev_.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(ad.GetAddressOf())) && SUCCEEDED(ad->GetDesc(&ds)))
            vendor = ds.VendorId;
    }

    bool hevc = s.codec == Codec::HEVC;
    MFT_REGISTER_TYPE_INFO inInfo{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Video, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264};
    UINT32 flags = MFT_ENUM_FLAG_SORTANDFILTER | (software_ ? MFT_ENUM_FLAG_SYNCMFT : MFT_ENUM_FLAG_HARDWARE);
    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, &inInfo, &outInfo, &acts, &n)) || n == 0) {
        if (acts) CoTaskMemFree(acts);
        logf("[encoder] Media Foundation: nenhum encoder %s %s.\n", codecName(s.codec),
             software_ ? "pelo processador" : "na placa de video");
        shutdown();
        return false;
    }
    // Prefere o encoder da mesma placa da tela ("VEN_10DE" = NVIDIA, "VEN_8086" = Intel, "VEN_1002" = AMD).
    UINT32 pick = 0;
    if (!software_ && vendor) {
        wchar_t want[16];
        swprintf(want, 16, L"VEN_%04X", vendor);
        for (UINT32 i = 0; i < n; i++) {
            wchar_t* ven = nullptr;
            UINT32 len = 0;
            if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &ven, &len)) && ven) {
                bool same = _wcsicmp(ven, want) == 0;
                CoTaskMemFree(ven);
                if (same) { pick = i; break; }
            }
        }
    }
    {
        wchar_t* fn = nullptr;
        UINT32 len = 0;
        std::string friendly = "Media Foundation";
        if (SUCCEEDED(acts[pick]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fn, &len)) && fn) {
            friendly = narrow(fn);
            CoTaskMemFree(fn);
        }
        name_ = friendly + (software_ ? " (processador)" : " (Media Foundation)");
    }
    HRESULT hr = acts[pick]->ActivateObject(IID_PPV_ARGS(mft_.GetAddressOf()));
    for (UINT32 i = 0; i < n; i++) acts[i]->Release();
    CoTaskMemFree(acts);
    if (FAILED(hr)) {
        logf("[encoder] %s: nao abriu (0x%08lx).\n", name_.c_str(), (unsigned long)hr);
        shutdown();
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(mft_->GetAttributes(attrs.GetAddressOf())) && attrs) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            async_ = true;
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        }
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }
    if (async_ && FAILED(mft_.As(&events_))) {
        shutdown();
        return false;
    }
    if (!software_) {
        UINT token = 0;
        if (FAILED(MFCreateDXGIDeviceManager(&token, devMgr_.GetAddressOf())) ||
            FAILED(devMgr_->ResetDevice(dev_.Get(), token)) ||
            FAILED(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)devMgr_.Get()))) {
            logf("[encoder] %s: nao aceitou a placa de video.\n", name_.c_str());
            shutdown();
            return false;
        }
    }

    // Ajustes de baixa latência: taxa constante, sem quadros B, keyframe só quando o celular pede.
    mft_.As(&api_);
    setUInt(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
    setUInt(CODECAPI_AVEncCommonMeanBitRate, (uint32_t)s.bitrateMbps * 1000000u);
    setBool(CODECAPI_AVLowLatencyMode, true);
    setUInt(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    setUInt(CODECAPI_AVEncMPVGOPSize, (uint32_t)s.fps * 60);
    setUInt(CODECAPI_AVEncCommonQualityVsSpeed, software_ ? 0 : 50);
    // Buffer de um quadro: cada quadro sai do tamanho certo, sem rajadas que atrasam a rede.
    setUInt(CODECAPI_AVEncCommonBufferSize, (uint32_t)((uint64_t)s.bitrateMbps * 1000000u / s.fps));

    ComPtr<IMFMediaType> outType;
    MFCreateMediaType(outType.GetAddressOf());
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)s.bitrateMbps * 1000000u);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, outW_, outH_);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, s.fps, 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, hevc ? 1 /* Main */ : eAVEncH264VProfile_Main);
    outType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    outType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    hr = mft_->SetOutputType(0, outType.Get(), 0);
    if (FAILED(hr)) {
        logf("[encoder] %s: formato de saida recusado (0x%08lx).\n", name_.c_str(), (unsigned long)hr);
        shutdown();
        return false;
    }

    ComPtr<IMFMediaType> inType;
    MFCreateMediaType(inType.GetAddressOf());
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, outW_, outH_);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, s.fps, 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = mft_->SetInputType(0, inType.Get(), 0);
    if (FAILED(hr)) {
        // Alguns encoders querem o tipo que eles mesmos oferecem: procura um NV12 na lista deles.
        for (DWORD i = 0;; i++) {
            ComPtr<IMFMediaType> t;
            if (FAILED(mft_->GetInputAvailableType(0, i, t.GetAddressOf()))) break;
            GUID sub{};
            t->GetGUID(MF_MT_SUBTYPE, &sub);
            if (sub != MFVideoFormat_NV12) continue;
            MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, outW_, outH_);
            MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, s.fps, 1);
            if (SUCCEEDED(hr = mft_->SetInputType(0, t.Get(), 0))) break;
        }
    }
    if (FAILED(hr)) {
        logf("[encoder] %s: formato de entrada recusado (0x%08lx).\n", name_.c_str(), (unsigned long)hr);
        shutdown();
        return false;
    }

    MFT_OUTPUT_STREAM_INFO si{};
    mft_->GetOutputStreamInfo(0, &si);
    providesSamples_ = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    outBufSize_ = std::max<DWORD>(si.cbSize, (DWORD)(outW_ * outH_ * 3 / 2));

    if (!setupConverter(s.width, s.height)) {
        logf("[encoder] %s: a placa nao converteu a imagem para o encoder.\n", name_.c_str());
        shutdown();
        return false;
    }

    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    ComPtr<IMFMediaType> cur;
    if (SUCCEEDED(mft_->GetOutputCurrentType(0, cur.GetAddressOf()))) {
        UINT32 len = 0;
        if (SUCCEEDED(cur->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &len)) && len > 0) {
            seqHeader_.resize(len);
            cur->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seqHeader_.data(), len, nullptr);
        }
    }
    frame_ = 0;
    needInput_ = 0;
    logf("[encoder] %s pronto: %s %dx%d @ %d fps, %d Mbps\n", name_.c_str(), codecName(s.codec), outW_, outH_, s.fps,
         s.bitrateMbps);
    return true;
}

bool MfEncoder::convert(ID3D11Texture2D* frame, ID3D11Texture2D*& nv12) {
    auto it = inViews_.find(frame);
    if (it == inViews_.end()) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{};
        iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11VideoProcessorInputView> view;
        if (FAILED(vdev_->CreateVideoProcessorInputView(frame, vpEnum_.Get(), &iv, view.GetAddressOf()))) return false;
        it = inViews_.emplace(frame, view).first;
    }
    int i = poolIdx_;
    poolIdx_ = (poolIdx_ + 1) % POOL;
    D3D11_VIDEO_PROCESSOR_STREAM st{};
    st.Enable = TRUE;
    st.pInputSurface = it->second.Get();
    if (FAILED(vctx_->VideoProcessorBlt(vp_.Get(), outView_[i].Get(), 0, 1, &st))) return false;
    nv12 = nv12_[i].Get();
    return true;
}

bool MfEncoder::makeSample(ID3D11Texture2D* nv12, ComPtr<IMFSample>& sample) {
    ComPtr<IMFMediaBuffer> buf;
    if (!software_) {
        if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12, 0, FALSE, buf.GetAddressOf()))) return false;
        ComPtr<IMF2DBuffer> b2;
        DWORD len = 0;
        if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->GetContiguousLength(&len))) buf->SetCurrentLength(len);
    } else {
        // Processador: copia a imagem NV12 da placa para a memória.
        ctx_->CopyResource(staging_.Get(), nv12);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        DWORD size = (DWORD)(outW_ * outH_ * 3 / 2);
        if (FAILED(MFCreateMemoryBuffer(size, buf.GetAddressOf()))) { ctx_->Unmap(staging_.Get(), 0); return false; }
        BYTE* dst = nullptr;
        buf->Lock(&dst, nullptr, nullptr);
        const uint8_t* src = (const uint8_t*)m.pData;
        for (int y = 0; y < outH_; y++) std::memcpy(dst + y * outW_, src + y * m.RowPitch, outW_);
        const uint8_t* uv = src + (size_t)m.RowPitch * outH_;
        BYTE* duv = dst + outW_ * outH_;
        for (int y = 0; y < outH_ / 2; y++) std::memcpy(duv + y * outW_, uv + y * m.RowPitch, outW_);
        buf->Unlock();
        buf->SetCurrentLength(size);
        ctx_->Unmap(staging_.Get(), 0);
    }
    if (FAILED(MFCreateSample(sample.GetAddressOf()))) return false;
    sample->AddBuffer(buf.Get());
    int64_t dur = 10'000'000LL / std::max(1, settings_.fps);
    sample->SetSampleTime(frame_ * dur);
    sample->SetSampleDuration(dur);
    frame_++;
    return true;
}

bool MfEncoder::pullOutput(std::vector<uint8_t>& out, bool& isKey, bool& got) {
    got = false;
    MFT_OUTPUT_DATA_BUFFER ob{};
    ob.dwStreamID = 0;
    ComPtr<IMFSample> own;
    if (!providesSamples_) {
        ComPtr<IMFMediaBuffer> b;
        if (FAILED(MFCreateMemoryBuffer(outBufSize_, b.GetAddressOf())) || FAILED(MFCreateSample(own.GetAddressOf())))
            return false;
        own->AddBuffer(b.Get());
        ob.pSample = own.Get();
    }
    DWORD status = 0;
    HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
    if (ob.pEvents) ob.pEvents->Release();
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        // O encoder mudou o formato de saída: aceita o novo e segue.
        ComPtr<IMFMediaType> t;
        if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, t.GetAddressOf()))) mft_->SetOutputType(0, t.Get(), 0);
        return true;
    }
    if (FAILED(hr)) {
        if (providesSamples_ && ob.pSample) ob.pSample->Release();
        return false;
    }
    IMFSample* smp = ob.pSample;
    if (!smp) return true;
    ComPtr<IMFMediaBuffer> buf;
    if (SUCCEEDED(smp->ConvertToContiguousBuffer(buf.GetAddressOf()))) {
        BYTE* p = nullptr;
        DWORD len = 0;
        if (SUCCEEDED(buf->Lock(&p, nullptr, &len))) {
            bool key = MFGetAttributeUINT32(smp, MFSampleExtension_CleanPoint, 0) != 0;
            size_t start = out.size();
            out.insert(out.end(), p, p + len);
            buf->Unlock();
            if (key) {
                isKey = true;
                // Sem SPS/PPS no keyframe o celular não consegue começar a decodificar: coloca na frente.
                if (seqHeader_.empty()) {
                    ComPtr<IMFMediaType> cur;
                    UINT32 sl = 0;
                    if (SUCCEEDED(mft_->GetOutputCurrentType(0, cur.GetAddressOf())) &&
                        SUCCEEDED(cur->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &sl)) && sl > 0) {
                        seqHeader_.resize(sl);
                        cur->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seqHeader_.data(), sl, nullptr);
                    }
                }
                if (!seqHeader_.empty() && !hasParameterSets(out, start, settings_.codec == Codec::HEVC))
                    out.insert(out.begin() + start, seqHeader_.begin(), seqHeader_.end());
            }
            got = true;
        }
    }
    if (providesSamples_) smp->Release();
    return true;
}

bool MfEncoder::encode(ID3D11Texture2D* frame, bool forceKeyframe, std::vector<uint8_t>& out, bool& isKeyframe) {
    out.clear();
    isKeyframe = false;
    if (!mft_) return false;
    ID3D11Texture2D* nv12 = nullptr;
    if (!convert(frame, nv12)) return false;
    ComPtr<IMFSample> sample;
    if (!makeSample(nv12, sample)) return false;
    if (forceKeyframe) setUInt(CODECAPI_AVEncVideoForceKeyFrame, 1);

    if (!async_) {
        // Encoder pelo processador (síncrono): entra o quadro, sai o que estiver pronto.
        HRESULT hr = mft_->ProcessInput(0, sample.Get(), 0);
        if (FAILED(hr) && hr != MF_E_NOTACCEPTING) return false;
        for (int i = 0; i < 4; i++) {
            bool got = false;
            if (!pullOutput(out, isKeyframe, got)) return false;
            if (!got) break;
        }
        return true;
    }

    // Encoder da placa (assíncrono): ele avisa quando quer um quadro (NeedInput) e quando tem um pronto
    // (HaveOutput). Espera o quadro desta chamada sair; se demorar, segue sem ele (sai na próxima).
    bool fed = false;
    if (needInput_ > 0) {
        if (FAILED(mft_->ProcessInput(0, sample.Get(), 0))) return false;
        needInput_--;
        fed = true;
    }
    uint64_t start = nowUs();
    uint64_t deadline = start + 100'000;
    while (true) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, ev.GetAddressOf());
        if (hr == MF_E_NO_EVENTS_AVAILABLE) {
            uint64_t now = nowUs();
            if (now > deadline) {
                if (!fed) logf("[encoder] %s nao pediu quadro em 100 ms.\n", name_.c_str());
                return true;
            }
            if (now - start < 3000) SwitchToThread();
            else Sleep(1);
            continue;
        }
        if (FAILED(hr)) return false;
        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        if (type == METransformNeedInput) {
            if (!fed) {
                if (FAILED(mft_->ProcessInput(0, sample.Get(), 0))) return false;
                fed = true;
                deadline = nowUs() + 60'000;
            } else {
                needInput_++;
            }
        } else if (type == METransformHaveOutput) {
            bool got = false;
            if (!pullOutput(out, isKeyframe, got)) return false;
            if (got && fed) return true;
        }
    }
}

bool MfEncoder::setBitrate(double mbps) {
    if (!api_) return false;
    settings_.bitrateMbps = (int)(mbps + 0.5);
    setUInt(CODECAPI_AVEncCommonMeanBitRate, (uint32_t)(mbps * 1e6));
    return true;
}

void MfEncoder::shutdown() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        if (!software_) mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
        ComPtr<IMFShutdown> sd;
        if (SUCCEEDED(mft_.As(&sd))) sd->Shutdown();
    }
    api_.Reset();
    events_.Reset();
    mft_.Reset();
    devMgr_.Reset();
    inViews_.clear();
    for (int i = 0; i < POOL; i++) { outView_[i].Reset(); nv12_[i].Reset(); }
    staging_.Reset();
    vp_.Reset();
    vpEnum_.Reset();
    vctx_.Reset();
    vdev_.Reset();
    seqHeader_.clear();
    async_ = false;
    if (dev_) {
        dev_.Reset();
        if (--g_mfUsers == 0) MFShutdown();
    }
    if (comInit_) {
        CoUninitialize();
        comInit_ = false;
    }
}

}  // namespace bg
