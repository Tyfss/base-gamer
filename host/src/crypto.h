#pragma once
// Criptografia usada pelo Base Gamer (via BCrypt, que já vem no Windows).
#include <cstddef>
#include <initializer_list>
#include <cstdint>
#include <string>
#include <vector>

namespace bg {

constexpr int KEY_SIZE = 32;

// HMAC-SHA256 sobre a concatenação das partes.
struct Bytes {
    const uint8_t* data;
    size_t size;
};
void hmacSha256(const uint8_t* key, size_t keyLen, std::initializer_list<Bytes> parts, uint8_t out[32]);

void randomBytes(uint8_t* out, size_t n);
bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n);

std::string toHex(const uint8_t* data, size_t n);
bool fromHex(const std::string& hex, uint8_t* out, size_t n);

// Cifra + autenticação de pacotes: AES-256-CTR (cifra) e HMAC-SHA256 truncado em 16 bytes (etiqueta),
// "encrypt-then-MAC". Escolhido no lugar do AES-GCM porque no Android o GCM custava ~80 µs por pacote
// (reiniciar a cifra a cada pacote); assim o celular usa objetos já prontos e fica em poucos µs.
// Uma chave por "fluxo" (vídeo, áudio, ping): cada uma é usada por uma thread só.
class AeadKey {
public:
    AeadKey() = default;
    AeadKey(const AeadKey&) = delete;
    AeadKey& operator=(const AeadKey&) = delete;
    ~AeadKey();
    bool init(const uint8_t key[KEY_SIZE]);
    // Cifra [len] bytes de [in] para [out] (buffers diferentes) e escreve a etiqueta de 16 bytes em [tag]:
    // tag = HMAC(chave de MAC, aad | cifrado). Fluxo de chave = AES(nonce | contador de bloco LE 4).
    // bigEndianCounter: contador de bloco no formato do AES-CTR padrão (assim o celular decifra com o AES-CTR
    // nativo do Android, bem mais rápido — usado no vídeo).
    bool seal(const uint8_t nonce[12], const uint8_t* aad, size_t aadLen, const uint8_t* in, size_t len, uint8_t* out,
              uint8_t tag[16], bool bigEndianCounter = false);
    // Só a cifra (sem etiqueta): out = in XOR fluxo de chave. Cifrar e decifrar são a mesma operação.
    bool xorStream(const uint8_t nonce[12], const uint8_t* in, size_t len, uint8_t* out, bool bigEndianCounter);

private:
    void* key_ = nullptr;   // AES-256 em modo ECB (gera o fluxo de chave)
    void* mac_ = nullptr;   // HMAC reaproveitável
    std::vector<uint8_t> blocks_, stream_;
};

inline Bytes bytesOf(const char* s) { return {(const uint8_t*)s, std::char_traits<char>::length(s)}; }

}  // namespace bg
