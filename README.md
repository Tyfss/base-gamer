# Base Gamer

Jogue os jogos do seu PC no celular Android — em casa ou fora dela — com o menor atraso possível.

*Play your PC games on your Android phone, at home or away, with the lowest possible input lag.
Free and open source (MIT).*

## Como funciona
- **PC (Windows 10/11):** captura a tela direto da placa de vídeo (DXGI), codifica em HEVC/H.264 no encoder da
  placa (AMD AMF ou Media Foundation para NVIDIA/Intel; processador como reserva) e envia por UDP com
  correção de erros. Controle de Xbox virtual (ViGEmBus), mouse e teclado, som, tela virtual para jogar com o
  monitor desligado e ligar/suspender o PC pelo celular.
- **Celular (Android 8+):** decodifica no hardware (MediaCodec em baixa latência), controles na tela ou
  controle Bluetooth, biblioteca de jogos do PC.
- **Fora de casa:** encontra o PC pela internet mesmo com CGNAT (STUN + "hole punching", com recados cifrados
  pelo ntfy.sh). Veja a [política de privacidade](PRIVACIDADE.md).

Em uma rede Wi-Fi 5 GHz, o atraso da tela do PC até a imagem decodificada no celular fica em ~17 ms.

## Baixar
Os instaladores ficam na página [Releases](../../releases): `Instalar Base Gamer X.exe` (PC) e
`Base Gamer X.apk` (celular).

## Compilar
- **PC:** `scripts/build-pc.sh` (Linux ou Git Bash no Windows). Precisa de Python com `pip install ziglang`
  e do NSIS (`makensis`). Gera `build/BaseGamerHost.exe` e `build/Instalar Base Gamer X.exe`.
- **Celular:** abra `client-android` no Android Studio, ou `gradle assembleRelease`.
- As versões oficiais são geradas pelo GitHub Actions (`.github/workflows/release.yml`).

## Estrutura
```
host/            programa do PC (C++20, Win32)
  src/           código
  res/           ícones, fontes (OFL) e versão do executável
  third_party/   AMD AMF (MIT), ViGEmClient (MIT), qrcodegen (MIT)
client-android/  app do celular (Kotlin)
instalador/      instalador do PC (NSIS) + ViGEmBus e Virtual Display Driver (MIT), assinados pelos autores
scripts/         compilação
```

## Code signing policy
Free code signing provided by [SignPath.io](https://about.signpath.io), certificate by
[SignPath Foundation](https://signpath.org).

- Committers and reviewers: [Tyfss](https://github.com/Tyfss)
- Approvers: [Tyfss](https://github.com/Tyfss)

Os executáveis assinados são gerados automaticamente pelo GitHub Actions a partir deste repositório; cada versão é
aprovada manualmente antes da assinatura.

Privacy policy: o Base Gamer não coleta dados nem manda nada para os desenvolvedores. Ele só fala com serviços de
terceiros (ntfy.sh e servidores STUN do Google e da Cloudflare) para o recurso "jogar fora de casa", que vem ligado
e pode ser desligado no programa do PC; isso é avisado durante a instalação. Detalhes em [PRIVACIDADE.md](PRIVACIDADE.md).

## Licença
MIT — veja [LICENSE](LICENSE). Componentes de terceiros e suas licenças: [LICENCAS.txt](LICENCAS.txt).
