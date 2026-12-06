#include "crypto.h"
#include <windows.h>
#include <bcrypt.h>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace bg {

static BCRYPT_ALG_HANDLE hmacAlg() {
    static BCRYPT_ALG_HANDLE alg = nullptr;
    static std::once_flag once;
    std::call_once(once, [] {
        BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    });
    return alg;
}

void hmacSha256(const uint8_t* key, size_t keyLen, std::initializer_list<Bytes> parts, uint8_t out[32]) {
    BCRYPT_HASH_HANDLE h = nullptr;
    std::memset(out, 0, 32);
    // Se o Windows falhar aqui, devolve lixo aleatório: nenhuma assinatura vai bater (nunca "tudo zero").
    if (BCryptCreateHash(hmacAlg(), &h, nullptr, 0, (PUCHAR)key, (ULONG)keyLen, 0) != 0) { randomBytes(out, 32); return; }
    for (auto& p : parts) BCryptHashData(h, (PUCHAR)p.data, (ULONG)p.size, 0);
    BCryptFinishHash(h, out, 32, 0);
    BCryptDestroyHash(h);
}

static BCRYPT_ALG_HANDLE aesEcbAlg() {
    static BCRYPT_ALG_HANDLE alg = nullptr;
    static std::once_flag once;
    std::call_once(once, [] {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0)
            BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB,
                              (ULONG)sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
    });
    return alg;
}

AeadKey::~AeadKey() {
    if (key_) BCryptDestroyKey((BCRYPT_KEY_HANDLE)key_);
    if (mac_) BCryptDestroyHash((BCRYPT_HASH_HANDLE)mac_);
}

bool AeadKey::init(const uint8_t key[KEY_SIZE]) {
    if (key_) BCryptDestroyKey((BCRYPT_KEY_HANDLE)key_);
    if (mac_) BCryptDestroyHash((BCRYPT_HASH_HANDLE)mac_);
    key_ = mac_ = nullptr;
    BCRYPT_KEY_HANDLE h = nullptr;
    if (!aesEcbAlg() || BCryptGenerateSymmetricKey(aesEcbAlg(), &h, nullptr, 0, (PUCHAR)key, KEY_SIZE, 0) != 0)
        return false;
    key_ = h;
    uint8_t macKey[32];
    hmacSha256(key, KEY_SIZE, {bytesOf("BG-MAC")}, macKey);
    BCRYPT_HASH_HANDLE m = nullptr;
    if (!hmacAlg() ||
        BCryptCreateHash(hmacAlg(), &m, nullptr, 0, macKey, sizeof(macKey), BCRYPT_HASH_REUSABLE_FLAG) != 0)
        return false;
    mac_ = m;
    return true;
}

bool AeadKey::xorStream(const uint8_t nonce[12], const uint8_t* in, size_t len, uint8_t* out, bool be) {
    if (!key_) return false;
    size_t nBlocks = (len + 15) / 16;
    if (!nBlocks) return true;
    blocks_.resize(nBlocks * 16);
    stream_.resize(nBlocks * 16);
    for (size_t i = 0; i < nBlocks; i++) {
        uint8_t* b = blocks_.data() + i * 16;
        std::memcpy(b, nonce, 12);
        if (be) { b[12] = (uint8_t)(i >> 24); b[13] = (uint8_t)(i >> 16); b[14] = (uint8_t)(i >> 8); b[15] = (uint8_t)i; }
        else { b[12] = (uint8_t)i; b[13] = (uint8_t)(i >> 8); b[14] = (uint8_t)(i >> 16); b[15] = (uint8_t)(i >> 24); }
    }
    ULONG got = 0;
    if (BCryptEncrypt((BCRYPT_KEY_HANDLE)key_, blocks_.data(), (ULONG)blocks_.size(), nullptr, nullptr, 0,
                      stream_.data(), (ULONG)stream_.size(), &got, 0) != 0)
        return false;
    for (size_t i = 0; i < len; i++) out[i] = in[i] ^ stream_[i];
    return true;
}

bool AeadKey::seal(const uint8_t nonce[12], const uint8_t* aad, size_t aadLen, const uint8_t* in, size_t len,
                   uint8_t* out, uint8_t tag[16], bool bigEndianCounter) {
    if (!key_ || !mac_) return false;
    if (!xorStream(nonce, in, len, out, bigEndianCounter)) return false;
    uint8_t full[32];
    BCRYPT_HASH_HANDLE m = (BCRYPT_HASH_HANDLE)mac_;
    if (BCryptHashData(m, (PUCHAR)aad, (ULONG)aadLen, 0) != 0 || BCryptHashData(m, out, (ULONG)len, 0) != 0 ||
        BCryptFinishHash(m, full, 32, 0) != 0)
        return false;
    std::memcpy(tag, full, 16);
    return true;
}

void randomBytes(uint8_t* out, size_t n) {
    BCryptGenRandom(nullptr, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) diff |= a[i] ^ b[i];
    return diff == 0;
}

std::string toHex(const uint8_t* data, size_t n) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < n; i++) {
        std::snprintf(b, sizeof(b), "%02x", data[i]);
        s += b;
    }
    return s;
}

bool fromHex(const std::string& hex, uint8_t* out, size_t n) {
    if (hex.size() != n * 2) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (std::sscanf(hex.c_str() + i * 2, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

}  // namespace bg
