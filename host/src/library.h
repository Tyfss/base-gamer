#pragma once
// Biblioteca de jogos do PC: o celular vê a lista (com capas) e escolhe qual abrir.
//  - Steam e Epic: encontrados sozinhos (com as capas da Steam).
//  - Manuais: qualquer .exe que o usuário adicionar na janela "Biblioteca de jogos".
// Lista dos manuais e dos escondidos: %APPDATA%\BaseGamer\jogos.txt (UTF-8).
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace bg {

struct Game {
    std::string id;        // "steam:1145360", "epic:Fortnite", "exe:1a2b3c4d"
    std::string name;      // UTF-8
    std::string source;    // "STEAM" | "EPIC" | "PC"
    std::wstring exe;      // executável (se conhecido)
    std::wstring folder;   // pasta do jogo (para saber se está aberto e para fechar)
    std::wstring launch;   // o que abrir: steam://..., com.epicgames.launcher://... ou o .exe
    std::wstring coverFile;// capa em arquivo (Steam); vazio = usar o ícone do .exe
};

class Library {
public:
    static Library& get();

    // Procura os jogos de novo (Steam/Epic/manuais). Rápido (só lê arquivos), pode ser chamado da janela.
    void rescan();
    std::vector<Game> games();
    unsigned version() const { return version_.load(); }

    // Adiciona um .exe escolhido pelo usuário. Devolve o nome usado.
    std::string addExe(const std::wstring& path);
    // Remove (manual) ou esconde (Steam/Epic) um jogo da lista.
    void remove(const std::string& id);
    // Mostra de novo os jogos escondidos.
    void unhideAll();

    // Abre o jogo. Se ele já estiver aberto, só traz a janela para a frente. false + [err] se falhar.
    bool launch(const std::string& id, std::string& err);
    // Traz a janela do jogo para a frente (para ele receber o controle).
    bool focus(const std::string& id);
    // Atalho de teclado no PC: "altenter" (tela cheia <-> janela na maioria dos jogos).
    void sendKeys(const std::string& combo);
    // Fecha o jogo (pede para fechar; se não fechar em 6 s, encerra). Roda em segundo plano.
    void close(const std::string& id);

    // Capa (JPEG ou PNG). Vazio se não tiver. Fica guardada na memória depois da primeira vez.
    std::vector<uint8_t> cover(const std::string& id);

private:
    Library() = default;
    bool find(const std::string& id, Game& out);
    std::atomic<unsigned> version_{0};
};

}  // namespace bg
