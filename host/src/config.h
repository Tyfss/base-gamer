#pragma once
// Configurações do Base Gamer Host, salvas em %APPDATA%\BaseGamer\config.ini.
#include <string>
#include <vector>

namespace bg {

struct Config {
    int monitor = -1;           // -1 = monitor principal
    int fps = 120;
    int bitrateMbps = 30;       // máximo da qualidade adaptativa
    std::string codec = "auto"; // auto | h264 | hevc
    std::string encoder = "auto"; // auto | amf | mf (encoder da placa pelo Windows) | software (processador)
    int port = 47800;
    bool startMinimized = false;
    bool remoteEnabled = true;    // jogar fora de casa (usa ntfy.sh e servidores STUN)
    bool virtualAlways = false;   // tela virtual sempre ligada (OBS para jogos que bloqueiam captura)
    bool phoneOnlyAudio = true;   // som só no celular (o PC fica mudo enquanto joga)
    std::string silentDevice;     // saída "silenciosa" escolhida (vazio = automático)

    // Identidade do PC (gerada na primeira vez; vai no QR code e na descoberta na rede).
    std::string hostId;
    std::string hostName;
    std::string pairKey;  // chave de pareamento (hex, 64 caracteres) — vai no QR code
};

// Celular autorizado (recebeu a própria chave ao parear pelo QR code).
struct Device {
    std::string id;       // 16 caracteres, gerado pelo celular
    std::string name;     // modelo do celular
    std::string keyHex;   // chave do aparelho (64 hex)
};

Config loadConfig();
void saveConfig(const Config& c);

std::vector<Device> loadDevices();
bool findDevice(const std::string& id, Device& out);
void saveDevice(const Device& d);
void removeDevice(const std::string& id);
unsigned devicesVersion();       // muda sempre que a lista muda (a janela recarrega)
std::string newPairKey();        // gera uma chave de pareamento nova (o QR code muda)

bool isAutostartEnabled();
void setAutostart(bool enabled);

}  // namespace bg
