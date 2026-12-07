#include <winsock2.h>
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

#include "amf_encoder.h"
#include "mf_encoder.h"
#include <memory>
#include "audio.h"
#include "capture.h"
#include "clock.h"
#include "engine.h"
#include "virtual_display.h"
#include <algorithm>
#include "remote.h"
#include "libserver.h"
#include "audio_route.h"
#include "input.h"
#include "cursor.h"
#include <cstdlib>
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "rate_control.h"

namespace bg {

static void setError(HostStatus& status, const std::string& e) {
    std::lock_guard<std::mutex> lock(status.mutex);
    status.error = e;
}

void runEngine(const Config& cfg, std::atomic<bool>& stop, HostStatus& status) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    {
        std::lock_guard<std::mutex> lock(status.mutex);
        status.running = true;
        status.error.clear();
        status.clientConnected = false;
    }

    auto monitors = listMonitors();
    // Monitor desligado e nenhuma outra tela: espera alguma aparecer (monitor ligado ou tela virtual).
    if (monitors.empty()) {
        logf("[captura] Nenhuma tela ligada no PC. Ligue o monitor ou use uma tela virtual. Esperando...\n");
        setError(status, "Nenhuma tela ligada no PC (ligue o monitor ou instale uma tela virtual).");
        while (!stop && monitors.empty()) {
            Sleep(2000);
            monitors = listMonitors();
        }
        if (stop) return;
        std::lock_guard<std::mutex> lock(status.mutex);
        status.error.clear();
    }
    int chosen = 0;
    for (auto& m : monitors)
        if (m.primary) chosen = m.index;
    if (cfg.monitor >= 0 && cfg.monitor < (int)monitors.size()) chosen = cfg.monitor;
    // Tela virtual sempre ligada: transmite a tela virtual de transmissão (ex.: projetor do OBS).
    {
        std::wstring vt = virtualCaptureDisplay();
        for (auto& m : monitors)
            if (!vt.empty() && m.deviceName == vt) chosen = m.index;
    }
    {
        std::lock_guard<std::mutex> lock(status.mutex);
        status.monitors.clear();
        for (auto& m : monitors) {
            char name[200];
            std::snprintf(name, sizeof(name), "%d: %dx%d%s", m.index + 1, m.width, m.height, m.primary ? " (principal)" : "");
            status.monitors.push_back(name);
        }
        status.monitorInUse = chosen;
    }
    for (auto& m : monitors)
        logf("[monitor] %d: %dx%d %ls%s%s\n", m.index + 1, m.width, m.height, m.deviceName.c_str(),
             m.primary ? " [principal]" : "", m.index == chosen ? "  <-- capturando" : "");

    DesktopCapture capture;
    if (!capture.init(monitors[chosen])) {
        setError(status, "Falha ao iniciar a captura da tela.");
        return;
    }

    EncoderSettings es;
    es.width = capture.width();
    es.height = capture.height();
    es.fps = cfg.fps;
    es.bitrateMbps = cfg.bitrateMbps;

    // Encoder de vídeo: depende da placa. AMD usa o AMF (o mais rápido nela); NVIDIA e Intel usam o encoder
    // da placa pelo Media Foundation do Windows; sem nenhum, o processador (720p). "encoder=" no config.ini força um.
    std::vector<std::string> backends;
    if (cfg.encoder == "amf") backends = {"amf"};
    else if (cfg.encoder == "mf") backends = {"mf"};
    else if (cfg.encoder == "software") backends = {"software"};
    else if (capture.vendorId() == 0x1002) backends = {"amf", "mf", "software"};
    else backends = {"mf", "software"};
    {
        char cpu[128] = "?";
        DWORD len = sizeof(cpu);
        RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                     RRF_RT_REG_SZ, nullptr, cpu, &len);
        std::string c = cpu;
        while (!c.empty() && c.back() == ' ') c.pop_back();
        while (!c.empty() && c.front() == ' ') c.erase(0, 1);
        logf("[placa] %ls | processador: %s\n", capture.gpuName().c_str(), c.c_str());
        std::lock_guard<std::mutex> lock(status.mutex);
        status.gpuName.clear();
        for (wchar_t w : capture.gpuName()) status.gpuName += (w < 128) ? (char)w : '?';
        status.cpuName = c;
    }
    std::string winVer = "Windows";
    {
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        OSVERSIONINFOW vi{};
        vi.dwOSVersionInfoSize = sizeof(vi);
        auto fn = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        if (fn && fn(&vi) == 0)
            winVer = std::string(vi.dwBuildNumber >= 22000 ? "Windows 11" : "Windows 10") + " (build " +
                     std::to_string(vi.dwBuildNumber) + ")";
    }
    std::unique_ptr<VideoEncoder> encoder;
    size_t backendIdx = 0;
    // Abre o encoder (o atual ou, se falhar, o próximo da lista). HEVC sem suporte: volta para H.264.
    auto openEncoder = [&](EncoderSettings ns) -> bool {
        for (; backendIdx < backends.size(); backendIdx++) {
            const std::string& b = backends[backendIdx];
            Codec order[2] = {ns.codec, Codec::H264};
            for (int k = 0; k < (ns.codec == Codec::HEVC ? 2 : 1); k++) {
                if (encoder) encoder->shutdown();
                if (b == "amf") encoder = std::make_unique<AmfEncoder>();
                else encoder = std::make_unique<MfEncoder>(b == "software");
                EncoderSettings t = ns;
                t.codec = order[k];
                if (b == "software") {
                    t.fps = std::min(t.fps, 60);
                    t.bitrateMbps = std::min(t.bitrateMbps, 10);
                }
                if (encoder->init(capture.device(), capture.context(), t)) return true;
                if (k == 0 && ns.codec == Codec::HEVC) logf("[encoder] HEVC nao disponivel, tentando H.264.\n");
            }
            logf("[encoder] %s nao funcionou nesta placa, tentando o proximo.\n", b.c_str());
        }
        encoder.reset();
        backendIdx = 0;
        return false;
    };
    if (!openEncoder(es)) {
        setError(status, "Nenhum encoder de video funcionou neste PC (driver da placa atualizado?).");
        return;
    }
    bool softwareEnc = backends[backendIdx] == "software";
    std::string gpuName, cpuName;
    {
        std::lock_guard<std::mutex> lock(status.mutex);
        gpuName = status.gpuName;
        cpuName = status.cpuName;
    }
    // Dados do PC que o celular coloca no resumo da sessão.
    const std::string macs = UdpServer::localMacs();  // para o celular ligar o PC (Wake-on-LAN)
    // IPv6 do PC: com o caminho aberto no roteador, o celular consegue ligar o PC de fora de casa.
    auto wakeIpv6 = []() {
        std::string out;
        for (auto& ip : remoteInfo().ipv6) out += (out.empty() ? "" : ",") + ip;
        return out;
    };
    auto hostInfo = [&]() {
        return gpuName + "\t" + cpuName + "\t" + (encoder ? encoder->name() : "-") + "\t" +
               (encoder ? codecName(encoder->codec()) : "-") + "\t" + winVer + "\t" + macs + "\t" + wakeIpv6();
    };
    if (softwareEnc) {
        es.fps = std::min(es.fps, 60);
        logf("[encoder] Sem encoder na placa de video: usando o processador (720p, ate 60 fps, ate 10 Mbps).\n");
    }

    InputInjector input;
    input.init();
    {
        const MonitorInfo& m = monitors[chosen];
        input.setScreenRect(m.left, m.top, m.width, m.height);
    }
    {
        std::lock_guard<std::mutex> lock(status.mutex);
        status.controlMode = input.usingVirtualPad() ? "Controle de Xbox virtual" : "Teclado (ViGEmBus nao encontrado)";
    }

    UdpServer server;
    server.setIdentity(cfg.hostId, cfg.hostName);
    server.setPairKey(cfg.pairKey);
    if (!server.start((uint16_t)cfg.port, &input)) {
        setError(status, "Nao consegui abrir a porta de rede (outro Base Gamer aberto?).");
        return;
    }
    setActiveServer(&server);
    server.setHostInfo(hostInfo());
    struct Unregister { ~Unregister() { setActiveServer(nullptr); } } unregisterServer;

    // Biblioteca de jogos: pedidos do celular atendidos numa thread própria.
    LibraryServer library(server);
    // Modo mouse do celular: posição e desenho do cursor (a captura da tela não inclui o cursor).
    CursorServer cursor(server, monitors[chosen].left, monitors[chosen].top, monitors[chosen].width,
                        monitors[chosen].height);
    server.onLibrary = [&library, &cursor](uint8_t type, std::string id) {
        if (type == MSG_CURSOR_SHAPE_REQUEST) cursor.requestShape((uint32_t)std::strtoul(id.c_str(), nullptr, 10));
        else library.enqueue(type, id);
    };
    struct StopLib {
        UdpServer& s;
        ~StopLib() { s.stop(); }  // para a rede antes da biblioteca sumir (nada mais chega no onLibrary)
    } stopLib{server};
    AudioCapture audio;
    audio.start([&server](const int16_t* pcm, int frames, int rate, uint64_t us) {
        if (server.hasClient()) server.sendAudio(pcm, frames, rate, us);
    });

    RateController rate(cfg.bitrateMbps, cfg.bitrateMbps < 5 ? cfg.bitrateMbps : 5);
    logf("[pronto] %s | %d fps | ate %d Mbps | aguardando o celular\n", cfg.hostName.c_str(), cfg.fps, cfg.bitrateMbps);

    uint64_t frameIntervalUs = 1000000ULL / cfg.fps;
    bool dirty = false, forceKey = false, lastConnected = false;
    uint64_t framePresentUs = 0, lastEncodeUs = 0, lastStatsUs = nowUs();
    double sendTokens = 1.0;
    uint64_t lastTokenUs = nowUs();
    PhoneOnlyAudio phoneAudio;
    uint64_t nextAudioRouteUs = 0;
    bool warnedNoSilent = false;
    uint32_t frameId = 0;
    std::vector<uint8_t> encoded;

    // Estatísticas
    int statFrames = 0;
    uint64_t statBytes = 0, statEncodeUs = 0, statMaxEncodeUs = 0, statPipelineUs = 0;

    // Passa a transmitir outra tela (monitor desligado, tela virtual etc.).
    bool fatalSwitch = false;
    auto switchTo = [&](const MonitorInfo& pick) -> bool {
        Codec cur = encoder ? encoder->codec() : Codec::H264;
        if (encoder) { encoder->shutdown(); encoder.reset(); }
        capture = DesktopCapture();
        if (!capture.init(pick)) return false;
        logf("[captura] Agora capturando %ls (%dx%d)\n", pick.deviceName.c_str(), pick.width, pick.height);
        es.width = capture.width();
        es.height = capture.height();
        EncoderSettings ns = es;
        ns.codec = cur;
        ns.bitrateMbps = (int)(rate.current() + 0.5);
        if (!openEncoder(ns)) { setError(status, "Erro no encoder de video."); fatalSwitch = true; return false; }
        softwareEnc = backends[backendIdx] == "software";
        input.setScreenRect(pick.left, pick.top, pick.width, pick.height);
        cursor.setRect(pick.left, pick.top, pick.width, pick.height);
        forceKey = true;
        return true;
    };
    uint64_t lastVirtualCheckUs = 0;
    bool keepAwake = false;
    bool lightProfile = false;
    uint64_t fecBoostUntilUs = 0;
    while (!stop) {
        ClientEvents ev = server.poll();
        if (ev.keyframeRequested) forceKey = true;
        int wantFps = es.fps;
        if (ev.newClient || ev.profileChanged) {
            if (ev.newClient) rate.onNewClient(nowUs());
            // Pela internet (dados móveis/outra rede) ou Wi-Fi 2,4 GHz: perfil econômico automático.
            // 60 fps e no máximo 15 Mbps: menos dados, menos fila na rede e menos travadas.
            bool remote = server.clientIsRemote();
            bool slow = server.clientSlowWifi();
            bool light = remote || slow;
            wantFps = light ? (cfg.fps < 60 ? cfg.fps : 60) : cfg.fps;
            double maxMbps = light ? (cfg.bitrateMbps < 15 ? cfg.bitrateMbps : 15) : cfg.bitrateMbps;
            if (softwareEnc) {
                wantFps = std::min(wantFps, 60);
                maxMbps = std::min(maxMbps, 10.0);
            }
            rate.setMax(maxMbps);
            // Correção de erros (20% de paridade) onde a rede perde pacotes: internet e Wi-Fi 2,4 GHz.
            lightProfile = light;
            fecBoostUntilUs = 0;
            server.setFecPercent(light ? 20 : 0);
            if (ev.profileChanged && encoder) encoder->setBitrate(rate.current());
            if (remote)
                logf("[fora de casa] Celular pela internet: perfil economico (%d fps, ate %.0f Mbps, correcao de erros 20%%)\n", wantFps, maxMbps);
            else if (slow)
                logf("[rede] Celular no Wi-Fi 2,4 GHz: perfil leve (%d fps, ate %.0f Mbps, envio mais devagar, correcao de erros 20%%)\n",
                     wantFps, maxMbps);
            else if (ev.profileChanged)
                logf("[rede] Celular no Wi-Fi rapido: perfil normal (%d fps, ate %.0f Mbps)\n", wantFps, maxMbps);
        }

        // Escolha do formato de vídeo: HEVC se o celular pedir e a placa conseguir; senão H.264.
        if (ev.newClient || ev.codecPreferenceChanged || ev.profileChanged) {
            Codec want = Codec::H264;
            if (cfg.codec == "hevc" || (cfg.codec == "auto" && server.clientWantsHevc())) want = Codec::HEVC;
            if (cfg.codec == "h264") want = Codec::H264;
            if (!encoder || want != encoder->codec() || !encoder->isOpen() || wantFps != es.fps) {
                es.fps = wantFps;
                frameIntervalUs = 1000000ULL / es.fps;
                EncoderSettings ns = es;
                ns.codec = want;
                ns.bitrateMbps = (int)(rate.current() + 0.5);
                if (!openEncoder(ns)) { setError(status, "Erro no encoder de video."); break; }
                softwareEnc = backends[backendIdx] == "software";
                server.setHostInfo(hostInfo());
            }
            forceKey = true;
        }
        NetReport report;
        if (server.takeReport(report)) {
            // Ainda perdendo quadros mesmo com a correção de erros: sobe para 35% por 10 s.
            if (lightProfile) {
                uint64_t t = nowUs();
                if (report.framesLost > 0) {
                    if (fecBoostUntilUs == 0) logf("[rede] Perdas continuam: correcao de erros 35%%\n");
                    fecBoostUntilUs = t + 10'000'000;
                    server.setFecPercent(35);
                } else if (fecBoostUntilUs && t > fecBoostUntilUs) {
                    fecBoostUntilUs = 0;
                    server.setFecPercent(20);
                    logf("[rede] Rede melhorou: correcao de erros 20%%\n");
                }
            }
            double prev = rate.current();
            double nb = rate.onReport(report, nowUs());
            if (nb > 0 && encoder->setBitrate(nb))
                logf("[qualidade] %.1f -> %.1f Mbps (%s)\n", prev, nb, rate.lastReason());
        }

        uint64_t now = nowUs();
        // Ritmo de envio por "fichas": ganha 1 ficha a cada intervalo (ex.: 120 por segundo), guarda no
        // máximo 2. Um quadro novo sai NA HORA se houver ficha — sem ficar esperando um relógio fixo
        // (o que dava ~8 ms de espera com jogos a 60 fps) — e a média nunca passa do FPS configurado
        // (jogos sem limite de FPS, como o Brotato a ~150, não estouram a rede).
        sendTokens = std::min(2.0, sendTokens + double(now - lastTokenUs) / double(frameIntervalUs));
        lastTokenUs = now;
        unsigned waitMs = 8;
        if (dirty) {
            double missing = 1.0 - sendTokens;
            uint64_t minGap = lastEncodeUs + frameIntervalUs / 2;
            uint64_t tokenAt = missing > 0 ? now + (uint64_t)(missing * frameIntervalUs) : now;
            uint64_t next = std::max(tokenAt, minGap);
            waitMs = next > now ? (unsigned)((next - now) / 1000) : 0;
        }
        uint64_t present = 0;
        CaptureResult cr = capture.acquire(waitMs, present);
        if (cr == CaptureResult::NewFrame) {
            dirty = true;
            framePresentUs = present;
        } else if (cr == CaptureResult::Lost) {
            // Acontece com UAC, troca de resolução, jogo em tela cheia exclusiva assumindo, etc.
            logf("[captura] Captura interrompida, tentando retomar...\n");
            int tries = 0;
            bool warnedNone = false, fatal = false;
            while (!stop) {
                if (capture.reinitDuplication()) break;
                if (++tries < 6) { Sleep(500); continue; }
                // A tela sumiu ou mudou (monitor desligado, resolução trocada): procura de novo.
                auto ms = listMonitors();
                if (ms.empty()) {
                    if (!warnedNone) logf("[captura] Nenhuma tela ligada no PC. Esperando o monitor ou uma tela virtual...\n");
                    warnedNone = true;
                    Sleep(1000);
                    continue;
                }
                const MonitorInfo* pick = nullptr;
                std::wstring vt = virtualCaptureDisplay();
                for (auto& m : ms) if (!vt.empty() && m.deviceName == vt) pick = &m;
                if (!pick) for (auto& m : ms) if (m.deviceName == capture.deviceName()) pick = &m;
                if (!pick) for (auto& m : ms) if (m.primary) pick = &m;
                if (!pick) pick = &ms[0];
                if (!switchTo(*pick)) {
                    if (fatalSwitch) { fatal = true; break; }
                    Sleep(1000);
                    continue;
                }
                break;
            }
            if (fatal) break;
            forceKey = true;
            continue;
        } else if (cr == CaptureResult::Error) {
            Sleep(5);
        }

        bool connected = server.hasClient();
        // Tela virtual sempre ligada: se a tela de transmissão mudou, passa para ela.
        if (now - lastVirtualCheckUs > 2'000'000) {
            lastVirtualCheckUs = now;
            std::wstring vt = virtualCaptureDisplay();
            if (!vt.empty() && vt != capture.deviceName()) {
                for (auto& m : listMonitors())
                    if (m.deviceName == vt) {
                        switchTo(m);
                        break;
                    }
                if (fatalSwitch) break;
            }
        }
        // Com o celular jogando, o Windows não apaga a tela nem dorme (senão a imagem para).
        if (connected != keepAwake) {
            keepAwake = connected;
            SetThreadExecutionState(connected ? (ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED) : ES_CONTINUOUS);
        }

        // Som só no celular: com o celular conectado e pedindo som, o PC toca numa saída silenciosa.
        bool wantPhoneOnly = cfg.phoneOnlyAudio && connected && server.clientWantsAudio();
        if (wantPhoneOnly != phoneAudio.active() && nowUs() >= nextAudioRouteUs) {
            nextAudioRouteUs = nowUs() + 1'000'000;
            if (wantPhoneOnly) {
                std::wstring dev = pickSilentDevice(std::wstring(cfg.silentDevice.begin(), cfg.silentDevice.end()));
                if (dev.empty()) {
                    if (!warnedNoSilent) {
                        warnedNoSilent = true;
                        logf("[som] Nao achei uma saida de som silenciosa (ex.: audio HDMI do monitor). O som sai no PC tambem.\n");
                    }
                } else if (!phoneAudio.enable(dev)) {
                    warnedNoSilent = true;
                }
                if (!phoneAudio.active()) nextAudioRouteUs = nowUs() + 60'000'000;  // não insiste a cada segundo
            } else {
                phoneAudio.restore();
            }
        }
        if (connected != lastConnected) {
            lastConnected = connected;
            std::lock_guard<std::mutex> lock(status.mutex);
            status.clientConnected = connected;
            status.clientName = connected ? server.clientName() : "";
            if (!connected) { status.fps = 0; status.mbps = 0; }
        }
        if (!connected) {
            dirty = false;  // sem celular: não guarda "quadro pendente" (o horário dele ficaria velho)
            continue;
        }

        now = nowUs();
        // Sai se houver ficha (ver acima) e se já passou meio intervalo desde o último quadro.
        sendTokens = std::min(2.0, sendTokens + double(now - lastTokenUs) / double(frameIntervalUs));
        lastTokenUs = now;
        bool due = dirty && sendTokens >= 1.0 && now - lastEncodeUs >= frameIntervalUs / 2;
        bool idleRefresh = now - lastEncodeUs > 1000000;  // tela parada: reenvia 1x por segundo
        if (!(forceKey || due || idleRefresh)) continue;

        uint64_t t0 = nowUs();
        bool isKey = false;
        if (!encoder->encode(capture.lastFrame(), forceKey, encoded, isKey)) {
            logf("[encoder] erro ao codificar, encerrando.\n");
            setError(status, "Erro no encoder de video.");
            break;
        }
        uint64_t encUs = nowUs() - t0;
        if (encoded.empty()) {  // o encoder ainda não devolveu este quadro (sai na próxima vez)
            dirty = false;
            lastEncodeUs = now;
            continue;
        }
        uint64_t captureUs = dirty ? framePresentUs : t0;
        server.sendFrame(encoded, isKey || forceKey, encoder->codec() == Codec::HEVC, frameId++, captureUs);
        uint64_t sentUs = nowUs();
        if (sentUs > captureUs) statPipelineUs += sentUs - captureUs;

        forceKey = false;
        dirty = false;
        lastEncodeUs = now;
        sendTokens = std::max(0.0, sendTokens - 1.0);

        statFrames++;
        statBytes += encoded.size();
        statEncodeUs += encUs;
        if (encUs > statMaxEncodeUs) statMaxEncodeUs = encUs;
        if (now - lastStatsUs >= 2000000) {
            double secs = (now - lastStatsUs) / 1e6;
            double fps = statFrames / secs, mbps = statBytes * 8 / secs / 1e6;
            double encMs = statFrames ? statEncodeUs / 1000.0 / statFrames : 0.0;
            logf("[stats] %5.1f fps | %5.1f Mbps | encode medio %.1f ms (max %.1f) | tela->enviado %.1f ms | comandos %3.0f/s\n",
                 fps, mbps, encMs, statMaxEncodeUs / 1000.0,
                 statFrames ? statPipelineUs / 1000.0 / statFrames : 0.0, server.takeInputCount() / secs);
            {
                std::lock_guard<std::mutex> lock(status.mutex);
                status.fps = fps; status.mbps = mbps; status.encodeMs = encMs;
                status.bitrateTarget = rate.current();
                status.codec = codecName(encoder->codec());
                status.encoderName = encoder->name();
            }
            statFrames = 0;
            statBytes = statEncodeUs = statMaxEncodeUs = statPipelineUs = 0;
            lastStatsUs = now;
        }
    }

    phoneAudio.restore();
    logf("[motor] parando...\n");
    audio.stop();
    if (encoder) encoder->shutdown();
    std::lock_guard<std::mutex> lock(status.mutex);
    status.running = false;
    status.clientConnected = false;
}

}  // namespace bg
