#pragma once
// "Som só no celular": enquanto o celular joga, o som do PC vai para uma saída que não toca em lugar
// nenhum (ex.: o áudio HDMI/DisplayPort da placa de vídeo num monitor sem caixa de som, ou os
// "Steam Streaming Speakers"). O Base Gamer captura dessa saída e manda para o celular; o PC fica mudo.
// Ao desconectar (ou fechar o programa), volta para a saída de antes.
#include <string>
#include <vector>

namespace bg {

struct AudioDevice {
    std::wstring id;
    std::wstring name;
    bool isDefault = false;
};

std::vector<AudioDevice> listOutputDevices();
// Melhor candidata a "saída silenciosa" (vazio = nenhuma). [preferred] = escolha do usuário, se existir.
std::wstring pickSilentDevice(const std::wstring& preferred);

class PhoneOnlyAudio {
public:
    // Troca a saída padrão do Windows para [deviceId]. Guarda a anterior para restaurar.
    bool enable(const std::wstring& deviceId);
    // Volta para a saída de antes (se tinha trocado).
    void restore();
    bool active() const { return !previous_.empty(); }

    // Se o programa fechou de repente com o som desviado, desfaz na próxima vez que abrir.
    static void restoreAfterCrash();

private:
    std::wstring previous_;
    std::vector<std::wstring> muted_;  // saídas que o Base Gamer deixou mudas
};

}  // namespace bg
