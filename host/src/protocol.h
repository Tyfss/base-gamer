// Base Gamer - protocolo de rede (versão 8: com autenticação)
//
// Tudo trafega por UDP na porta 47800 (padrão). Todos os números são little-endian.
// O app Android (client-android/.../Protocol.kt) implementa exatamente o mesmo formato.
//
// ---------------------------------------------------------------------------
// PC -> celular
// ---------------------------------------------------------------------------
// VIDEO (type = 0x01): um frame H.264 (Annex-B) é dividido em vários pacotes.
//   offset  tamanho  campo
//   0       1        type = 0x01
//   1       1        flags (bit0 = keyframe/IDR, bit1 = vídeo em HEVC; desligado = H.264)
//   2       2        packetIndex   (0 .. packetCount-1)
//   4       2        packetCount
//   6       2        payloadSize   (bytes de vídeo neste pacote)
//   8       4        frameId       (cresce 1 a cada frame)
//   12      8        captureTimeUs (relógio do PC: quando o frame apareceu na tela)
//   20      8        sendTimeUs    (relógio do PC: quando o frame começou a ser enviado)
//   28      ...      payload (até MAX_PAYLOAD bytes)
//
// AUDIO (type = 0x03): um pedaço de 5 ms do som do PC, sem compressão (PCM 16 bits, intercalado).
//   0   1  type = 0x03
//   1   1  channels (2)
//   2   2  frames   (amostras por canal neste pacote; 240 a 48 kHz)
//   4   4  sampleRate (ex.: 48000)
//   8   4  seq (cresce 1 por pacote; buracos = pacotes perdidos)
//   12  8  captureTimeUs (relógio do PC)
//   20  ... PCM int16 little-endian, intercalado (L R L R ...)
//
// DISCOVER_REPLY (0x04): resposta do PC a um DISCOVER (procura de PCs na rede).
//   0   1  type = 0x04
//   1   1  versão do protocolo (7)
//   2   2  porta
//   4   16 id do PC (texto, 16 caracteres hex)
//   20  1  tamanho do nome
//   21  .. nome do PC (UTF-8, até 64 bytes)
//
// PONG (type = 0x02): resposta a um PING.
//   0  1  type = 0x02
//   1  7  (reservado, zeros)
//   8  8  clientTimeUs (ecoado do PING)
//   16 8  hostTimeUs   (relógio do PC no momento da resposta)
//
// ---------------------------------------------------------------------------
// SEGURANÇA (versão 8)
// ---------------------------------------------------------------------------
// Chaves: K_pair (no QR code) e K_dev (uma por celular, entregue no 1º pareamento).
// 1) celular -> AUTH_REQUEST (0x16): type, ver, deviceId[16], clientNonce[16], mode (0 = já tenho K_dev,
//    1 = parear com K_pair do QR), nameLen, name.
// 2) PC -> AUTH_CHALLENGE (0x05): type, serverNonce[16], clientNonce[16].
// 3) celular -> AUTH_PROOF (0x17): type, mode, deviceId[16], prova[32] = HMAC(K, "BG-AUTH"|cn|sn|deviceId),
//    onde K = K_dev (mode 0) ou K_pair (mode 1).
// 4) PC -> AUTH_RESULT (0x06): type, status (0 = ok, 1 = recusado), provaDoPC[32] = HMAC(K, "BG-OK"|cn|sn),
//    e se mode 1: K_dev cifrada[32] = K_dev XOR HMAC(K_pair, "BG-KDEV"|cn|sn).
// Chave da sessão: Ks = HMAC(K, "BG-SESSION"|cn|sn).
// Depois disso, TODA mensagem celular -> PC (HELLO, PING, KEYFRAME_REQUEST, INPUT, REPORT) termina com
//   contador u32 + assinatura[12] = primeiros 12 bytes de HMAC(Ks, corpo|contador).
// O PC descarta mensagens sem assinatura válida ou repetidas (janela de 64 contadores).

// ---------------------------------------------------------------------------
// celular -> PC
// ---------------------------------------------------------------------------
// HELLO (0x10): "estou aqui, me mande vídeo". Enviado a cada 1 s. Sem HELLO por 5 s = PC para de enviar.
//   byte 1 = flags: bit0 = quero áudio (o PC só manda som se este bit estiver ligado),
//                   bit1 = quero HEVC (o celular tem decoder HEVC e a opção está ligada).
// KEYFRAME_REQUEST (0x11): perdi pacotes, mande um frame completo (IDR).
// PING (0x12): bytes 8..15 = clientTimeUs. Usado para medir o ping e sincronizar relógios.
//   HELLO, KEYFRAME_REQUEST e PING têm 16 bytes; os não usados são zero.
//
// DISCOVER (0x15): "tem algum Base Gamer aí?" — enviado em broadcast para a rede toda (16 bytes, zeros).
//
// INPUT (0x13): estado completo do controle (layout Xbox). 24 bytes.
//   0   1  type = 0x13
//   1   1  (reservado)
//   2   2  buttons (bits iguais ao XInput: DPAD_UP=0x1 ... Y=0x8000)
//   4   4  seq (cresce a cada envio; o PC ignora pacotes mais velhos que o último aplicado)
//   8   1  leftTrigger  (0..255)
//   9   1  rightTrigger (0..255)
//   10  2  (reservado)
//   12  2  leftX   (int16, -32768..32767, direita = positivo)
//   14  2  leftY   (int16, cima = positivo)
//   16  2  rightX
//   18  2  rightY
//   20  4  (reservado)
//
// REPORT (0x14): boletim da rede, a cada 250 ms. 24 bytes. Usado pela qualidade adaptativa.
//   0   1  type = 0x14
//   2   2  framesLost     (quadros perdidos nesta janela)
//   4   4  framesReceived (quadros completos nesta janela)
//   8   4  avgNetUs   (média do tempo "PC começou a enviar -> último pacote chegou")
//   12  4  minNetUs   (menor desses tempos na janela)
//   16  4  maxNetUs   (maior desses tempos na janela)
//
//   O celular envia na hora em que algo muda e repete o estado periodicamente
//   (assim, se um pacote se perder, o botão não fica "preso").

#pragma once
#include <cstdint>

namespace bg {

constexpr uint16_t DEFAULT_PORT = 47800;
constexpr int VIDEO_HEADER_SIZE = 28;
constexpr int MAX_PAYLOAD = 1200;  // cabe numa MTU de Wi-Fi sem fragmentar

constexpr uint8_t MSG_VIDEO = 0x01;
constexpr uint8_t MSG_PONG = 0x02;
constexpr uint8_t MSG_AUDIO = 0x03;
constexpr uint8_t MSG_DISCOVER_REPLY = 0x04;
constexpr uint8_t PROTOCOL_VERSION = 13;
// v13: vídeo com contador de bloco do AES-CTR padrão (o celular decifra com o AES nativo, mais rápido);
// teclado cifrado (chave HMAC(sessão, "BG-ENC-PH"), bloco = 'K','B','D',0 | nonce 8 | contador 4).
// v12: biblioteca de jogos. Celular -> PC (assinadas): LIB_REQUEST, COVER_REQUEST [len][id], LAUNCH [len][id],
// CLOSE_GAME [len][id]. PC -> celular (cifradas, fluxo "LIB"): LIB_LIST [seq 2][total 2][texto],
// COVER [len][id][seq 2][total 2][tamanho 4][dados], LAUNCH_RESULT [status][mensagem].
constexpr uint8_t MSG_LIB_LIST = 0x08;
constexpr uint8_t MSG_COVER = 0x09;
constexpr uint8_t MSG_LAUNCH_RESULT = 0x0A;
constexpr uint8_t MSG_LIB_REQUEST = 0x18;
constexpr uint8_t MSG_COVER_REQUEST = 0x19;
constexpr uint8_t MSG_LAUNCH = 0x1A;
constexpr uint8_t MSG_CLOSE_GAME = 0x1B;
constexpr uint8_t MSG_FOCUS_GAME = 0x1C;  // [len][id]: trazer a janela do jogo para a frente
constexpr uint8_t MSG_KEYS = 0x1D;        // [len]["altenter"]: atalho de teclado no PC
constexpr uint8_t MSG_POWER = 0x22;       // [len]["suspender"|"desligar"|"reiniciar"] (v1.6+)
constexpr int LIB_CHUNK = 1100;
// Mouse e teclado pelo celular (v12+, opcionais: celulares antigos simplesmente não mandam).
// celular -> PC (assinadas):
//  MOUSE (0x1E), 20 bytes: [tipo][botões: bit0 esq, bit1 dir, bit2 meio][flags: bit0 = posição absoluta][0]
//    [seq 4][dx i16][dy i16][roda i16 (120 = 1 clique)][roda horizontal i16][x u16][y u16]
//    x/y absolutos vão de 0 a 65535 dentro da imagem transmitida. Os botões são o ESTADO (o celular repete).
//  KEYBOARD (0x1F): [tipo][n][nonce 8][n eventos de 5 bytes CIFRADOS: id u16, tipo u8, código u16]
//    tipo do evento: 0 = tecla (código virtual do Windows) desce, 1 = sobe, 2 = caractere (UTF-16), 3 = tecla toca.
//    O celular reenvia os últimos eventos algumas vezes; o PC aplica só os de id novo (nada se perde, nada repete).
//  CURSOR_SHAPE_REQUEST (0x20): [len][id do desenho, em texto]
// HELLO: bit2 (HELLO_FLAG_CURSOR) = modo mouse ligado -> o PC passa a mandar o cursor.
// PC -> celular (cifradas, fluxo "LIB"):
//  CURSOR_POS (0x0B), 10 bytes: [tipo][visível][id do desenho 4][x u16][y u16] (0..65535 na imagem)
//  CURSOR_SHAPE (0x0C): [tipo][0][id 4][largura][altura][hotX][hotY][seq 2][total 2][BGRA...]
constexpr uint8_t MSG_CURSOR_POS = 0x0B;
constexpr uint8_t MSG_CURSOR_SHAPE = 0x0C;
constexpr uint8_t MSG_MOUSE = 0x1E;
constexpr uint8_t MSG_KEYBOARD = 0x1F;
constexpr uint8_t MSG_CURSOR_SHAPE_REQUEST = 0x20;
constexpr int MOUSE_MESSAGE_SIZE = 20;
constexpr int CURSOR_CHUNK = 1024;
// Dados do PC para o resumo da sessão (placa, processador, encoder, Windows). Celular pede (assinada,
// mesmo formato da biblioteca), PC responde (cifrada, fluxo "LIB"): [tipo][texto "placa\tprocessador\tencoder\tformato\twindows"].
constexpr uint8_t MSG_HOST_INFO = 0x0D;
constexpr uint8_t MSG_HOST_INFO_REQUEST = 0x21;
// v10: vídeo, áudio e PONG vão cifrados: [tipo][contador 8][dados cifrados][etiqueta 16].
// Chave K = HMAC(sessão, "BG-ENC-PC"); cifra AES-256-CTR com blocos (id do fluxo 4 | contador 8 | nº do bloco LE 4);
// etiqueta = HMAC(HMAC(K, "BG-MAC"), tipo|contador|cifrado)[0..16]. (v9 usava AES-GCM: lento demais no Android.)
// v11: o VÍDEO é cifrado por quadro inteiro (pacotes de vídeo não levam contador/etiqueta próprios):
//   quadro enviado = cifrado || etiqueta 16; nonce = 'V','F','R',0 | id do quadro (4) | 0 (4) | nº do bloco;
//   etiqueta = HMAC(macKey, id do quadro 4 | flags 1 | horário da captura 8 | cifrado)[0..16].
constexpr int SEAL_OVERHEAD = 8 + 16;
constexpr uint8_t MSG_AUTH_CHALLENGE = 0x05;
constexpr uint8_t MSG_PUNCH = 0x07;
// Correção de erros (FEC) do vídeo: depois dos k pacotes de dados de um quadro, o PC manda m pacotes de
// paridade. A paridade j é o XOR dos pacotes de dados i com i % m == j (pacotes curtos completados com zeros).
// Assim o celular reconstrói sozinho até 1 pacote perdido por grupo — inclusive uma rajada de até m pacotes
// seguidos (o tipo de perda do Wi-Fi 2,4 GHz e do 4G) — sem pedir keyframe.
//   [0] tipo  [1] flags  [2] j u16  [4] k u16  [6] m u16  [8] id do quadro u32  [12] captura u64
//   [20] envio u64  [28] tamanho total do quadro u32  [32] paridade (MAX_PAYLOAD bytes)
constexpr uint8_t MSG_VIDEO_FEC = 0x0E;
constexpr int FEC_HEADER_SIZE = 32;  // PC -> celular: só abre caminho no NAT (fora de casa); o celular ignora
constexpr uint8_t MSG_AUTH_RESULT = 0x06;
constexpr uint8_t MSG_AUTH_REQUEST = 0x16;
constexpr uint8_t MSG_AUTH_PROOF = 0x17;
constexpr int NONCE_SIZE = 16;
constexpr int MAC_TRAILER_SIZE = 16;  // contador (4) + assinatura (12)
constexpr int AUDIO_HEADER_SIZE = 20;
constexpr uint8_t MSG_HELLO = 0x10;
constexpr uint8_t MSG_KEYFRAME_REQUEST = 0x11;
constexpr uint8_t MSG_PING = 0x12;
constexpr uint8_t MSG_INPUT = 0x13;
constexpr int INPUT_MESSAGE_SIZE = 24;
constexpr uint8_t MSG_REPORT = 0x14;
constexpr uint8_t MSG_DISCOVER = 0x15;
constexpr int REPORT_MESSAGE_SIZE = 24;

constexpr uint8_t FLAG_KEYFRAME = 0x01;
constexpr uint8_t HELLO_FLAG_AUDIO = 0x01;
constexpr uint8_t HELLO_FLAG_HEVC = 0x02;
constexpr uint8_t HELLO_FLAG_CURSOR = 0x04;
// bit3: celular num Wi-Fi lento (2,4 GHz) -> PC usa o perfil leve e envia os quadros grandes mais devagar.
constexpr uint8_t HELLO_FLAG_SLOW_WIFI = 0x08;
constexpr uint8_t FLAG_HEVC = 0x02;

inline void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
inline void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = uint8_t(v >> (8 * i)); }
inline void put64(uint8_t* p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = uint8_t(v >> (8 * i)); }
inline uint16_t get16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
inline uint32_t get32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
inline uint64_t get64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

}  // namespace bg
