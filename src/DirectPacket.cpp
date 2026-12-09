// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "braincloud/internal/DirectPacket.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#if defined(BC_DIRECT_PACKET_OPENSSL)
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <memory>
#elif defined(BC_DIRECT_PACKET_MBEDTLS)
extern "C"
{
#include <mbedtls/constant_time.h>
}
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/chachapoly.h>
#elif defined(__APPLE__)
#include <CommonCrypto/CommonHMAC.h>
#elif defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

#if defined(BRAINCLOUD_DIRECT_CONNECT_ENCRYPTION) && \
    (defined(BC_DIRECT_PACKET_CRYPTOKIT) || defined(MBEDTLS_CHACHAPOLY_C) || \
     (defined(BC_DIRECT_PACKET_OPENSSL) && OPENSSL_VERSION_NUMBER >= 0x10100000L && !defined(OPENSSL_NO_CHACHA) && !defined(OPENSSL_NO_POLY1305)))
#define BC_DIRECT_PACKET_CHACHA
#endif

#if defined(BC_DIRECT_PACKET_CHACHA) && defined(BC_DIRECT_PACKET_CRYPTOKIT)
extern "C"
{
    int32_t bc_cpp_direct_chacha20poly1305_available();
    int32_t bc_cpp_direct_chacha20poly1305_seal(const uint8_t* key, const uint8_t* nonce,
        const uint8_t* aad, int32_t aadLength, const uint8_t* input, int32_t offset,
        int32_t length, uint8_t* output);
    int32_t bc_cpp_direct_chacha20poly1305_open(const uint8_t* key, const uint8_t* nonce,
        const uint8_t* aad, int32_t aadLength, const uint8_t* input, int32_t offset,
        int32_t length, uint8_t* output);
}
#endif

namespace BrainCloud
{
namespace DirectPacket
{
namespace
{
    constexpr size_t SEQUENCE_OFFSET = 11;

    const char* cipherName(Cipher cipher)
    {
        switch (cipher)
        {
            case Cipher::HmacSha256: return "hmac-sha256";
            case Cipher::ChaCha20Poly1305: return "chacha20-poly1305";
        }
        return nullptr;
    }

    void wipe(Key& key)
    {
#if defined(BC_DIRECT_PACKET_OPENSSL)
        OPENSSL_cleanse(key.data(), key.size());
#elif defined(BC_DIRECT_PACKET_MBEDTLS)
        mbedtls_platform_zeroize(key.data(), key.size());
#else
        volatile uint8_t* bytes = key.data();
        for (size_t i = 0; i < key.size(); ++i) bytes[i] = 0;
#endif
    }

    Key hmac(const uint8_t* key, size_t keySize, const uint8_t* data, size_t size)
    {
        Key digest{};
#if defined(BC_DIRECT_PACKET_OPENSSL)
        if (!HMAC(EVP_sha256(), key, static_cast<int>(keySize), data, size, digest.data(), nullptr))
            throw std::runtime_error("Direct Connect HMAC-SHA256 failed");
#elif defined(BC_DIRECT_PACKET_MBEDTLS)
        if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                            key, keySize, data, size, digest.data()) != 0)
            throw std::runtime_error("Direct Connect HMAC-SHA256 failed");
#elif defined(__APPLE__)
        CCHmac(kCCHmacAlgSHA256, key, keySize, data, size, digest.data());
#elif defined(_WIN32)
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr,
                                        BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0)
            throw std::runtime_error("Direct Connect HMAC-SHA256 provider unavailable");

        BCRYPT_HASH_HANDLE hash = nullptr;
        auto status = BCryptCreateHash(algorithm, &hash, nullptr, 0,
                                       const_cast<PUCHAR>(key), static_cast<ULONG>(keySize), 0);
        if (status == 0)
            status = BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(size), 0);
        if (status == 0)
            status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
        if (hash) BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(algorithm, 0);
        if (status != 0) throw std::runtime_error("Direct Connect HMAC-SHA256 failed");
#else
#error Direct Connect requires a SHA-256 HMAC provider
#endif
        return digest;
    }

    bool sameTag(const uint8_t* expected, const uint8_t* received)
    {
#if defined(BC_DIRECT_PACKET_OPENSSL)
        return CRYPTO_memcmp(expected, received, TAG_LENGTH) == 0;
#elif defined(BC_DIRECT_PACKET_MBEDTLS)
        return mbedtls_ct_memcmp(expected, received, TAG_LENGTH) == 0;
#else
        volatile uint8_t difference = 0;
        for (size_t i = 0; i < TAG_LENGTH; ++i)
            difference |= expected[i] ^ received[i];
        return difference == 0;
#endif
    }

#ifdef BC_DIRECT_PACKET_CHACHA
    bool chacha(bool encrypt, const Key& key, const uint8_t* header, const uint8_t* input,
                size_t size, uint8_t* output)
    {
        // The four zero bytes precede the sequence in network byte order.
        std::array<uint8_t, 12> nonce{};
        std::copy_n(header + SEQUENCE_OFFSET, 8, nonce.begin() + 4);
#if defined(BC_DIRECT_PACKET_CRYPTOKIT)
        // The bridge writes the tag immediately after the ciphertext, as in C#.
        if (encrypt)
            return bc_cpp_direct_chacha20poly1305_seal(key.data(), nonce.data(), header, HEADER_LENGTH,
                input, 0, static_cast<int32_t>(size), output) == 0;
        return bc_cpp_direct_chacha20poly1305_open(key.data(), nonce.data(), header, HEADER_LENGTH,
            input, 0, static_cast<int32_t>(size + TAG_LENGTH), output) == 0;
#elif defined(BC_DIRECT_PACKET_MBEDTLS)
        mbedtls_chachapoly_context context;
        mbedtls_chachapoly_init(&context);
        int status = mbedtls_chachapoly_setkey(&context, key.data());
        if (status == 0 && encrypt)
            status = mbedtls_chachapoly_encrypt_and_tag(&context, size, nonce.data(),
                header, HEADER_LENGTH, input, output, output + size);
        if (status == 0 && !encrypt)
            status = mbedtls_chachapoly_auth_decrypt(&context, size, nonce.data(),
                header, HEADER_LENGTH, input + size, input, output);
        mbedtls_chachapoly_free(&context);
        return status == 0;
#else
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
            EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
        int written = 0;
        int finalSize = 0;
        if (!context ||
            EVP_CipherInit_ex(context.get(), EVP_chacha20_poly1305(), nullptr,
                              key.data(), nonce.data(), encrypt) != 1 ||
            EVP_CipherUpdate(context.get(), nullptr, &written, header, HEADER_LENGTH) != 1 ||
            EVP_CipherUpdate(context.get(), output, &written, input, static_cast<int>(size)) != 1)
            return false;
        if (!encrypt && EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_AEAD_SET_TAG, TAG_LENGTH,
                                           const_cast<uint8_t*>(input + size)) != 1)
            return false;
        std::array<uint8_t, EVP_MAX_BLOCK_LENGTH> finalBlock{};
        if (EVP_CipherFinal_ex(context.get(), finalBlock.data(), &finalSize) != 1 ||
            finalSize != 0 || written != static_cast<int>(size))
            return false;
        return !encrypt || EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_AEAD_GET_TAG,
                                               TAG_LENGTH, output + size) == 1;
#endif
    }
#endif
}

bool isSupported(Cipher cipher)
{
#ifdef BC_DIRECT_PACKET_CHACHA
    if (cipher == Cipher::ChaCha20Poly1305)
    {
#if defined(BC_DIRECT_PACKET_CRYPTOKIT)
        return bc_cpp_direct_chacha20poly1305_available() != 0;
#elif defined(BC_DIRECT_PACKET_OPENSSL)
        // OpenSSL can compile in the cipher while its runtime configuration disables it.
        static const bool available = [] {
            std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
                EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
            return context && EVP_EncryptInit_ex(context.get(), EVP_chacha20_poly1305(),
                                                 nullptr, nullptr, nullptr) == 1;
        }();
        return available;
#else
        return true;
#endif
    }
#endif
    return cipher == Cipher::HmacSha256;
}

Key extractKey(const PairKey& pairKey)
{
    static const uint8_t salt[] = "brainCloud direct connect";
    return hmac(salt, sizeof(salt) - 1, pairKey.data(), pairKey.size());
}

Key deriveKeyFromExtracted(const Key& extracted, Cipher cipher, const Header& header)
{
    if (!isSupported(cipher)) throw std::invalid_argument("Unsupported Direct Connect cipher");
    const char* name = cipherName(cipher);
    Bytes info;
    info.insert(info.end(), name, name + std::strlen(name));
    info.push_back(0);
    info.push_back(header.sender);
    info.push_back(header.receiver);
    info.insert(info.end(), header.epoch.begin(), header.epoch.end());
    // A 32-byte output takes exactly the first HKDF-Expand block.
    info.push_back(1);
    return hmac(extracted.data(), extracted.size(), info.data(), info.size());
}

Key deriveKey(const PairKey& pairKey, Cipher cipher, const Header& header)
{
    struct ExtractedKey
    {
        Key bytes;
        ~ExtractedKey() { wipe(bytes); }
    };
    const ExtractedKey extracted{extractKey(pairKey)};
    return deriveKeyFromExtracted(extracted.bytes, cipher, header);
}

Bytes seal(Cipher cipher, const Key& key, const Header& header,
           const uint8_t* payload, size_t size)
{
    if (!isSupported(cipher)) throw std::invalid_argument("Unsupported Direct Connect cipher");
    if (size > MAX_DATAGRAM_LENGTH - OVERHEAD || (!payload && size))
        throw std::invalid_argument("Invalid Direct Connect payload");

    Bytes datagram(OVERHEAD + size);
    datagram[0] = FORMAT;
    datagram[1] = header.sender;
    datagram[2] = header.receiver;
    std::copy(header.epoch.begin(), header.epoch.end(), datagram.begin() + 3);
    for (size_t i = 0; i < 8; ++i)
        datagram[SEQUENCE_OFFSET + i] = static_cast<uint8_t>(header.sequence >> (56 - 8 * i));

    uint8_t* body = datagram.data() + HEADER_LENGTH;
    uint8_t* tag = body + size;
#ifdef BC_DIRECT_PACKET_CHACHA
    if (cipher == Cipher::ChaCha20Poly1305)
    {
        if (!chacha(true, key, datagram.data(), size ? payload : body, size, body))
            throw std::runtime_error("Direct Connect encryption failed");
        return datagram;
    }
#endif
    if (size) std::copy_n(payload, size, body);
    const Key digest = hmac(key.data(), key.size(), datagram.data(), HEADER_LENGTH + size);
    std::copy_n(digest.begin(), TAG_LENGTH, tag);
    return datagram;
}

bool tryReadHeader(const uint8_t* datagram, size_t size, Header& header)
{
    if (!datagram || size < OVERHEAD || size > MAX_DATAGRAM_LENGTH || datagram[0] != FORMAT)
        return false;

    header.sender = datagram[1];
    header.receiver = datagram[2];
    std::copy_n(datagram + 3, header.epoch.size(), header.epoch.begin());
    header.sequence = 0;
    for (size_t i = 0; i < 8; ++i)
        header.sequence = (header.sequence << 8) | datagram[SEQUENCE_OFFSET + i];
    return true;
}

bool open(Cipher cipher, const Key& key, uint8_t expectedSender, uint8_t expectedReceiver,
          const uint8_t* datagram, size_t size, Bytes& payload)
{
    Header header;
    if (!tryReadHeader(datagram, size, header) || header.sender != expectedSender ||
        header.receiver != expectedReceiver || !isSupported(cipher))
        return false;

    const uint8_t* body = datagram + HEADER_LENGTH;
    const size_t payloadSize = size - OVERHEAD;
    const uint8_t* tag = body + payloadSize;
#ifdef BC_DIRECT_PACKET_CHACHA
    if (cipher == Cipher::ChaCha20Poly1305)
    {
        Bytes plaintext(payloadSize);
        uint8_t empty = 0;
        if (!chacha(false, key, datagram, body, payloadSize,
                    payloadSize ? plaintext.data() : &empty))
            return false;
        payload.swap(plaintext);
        return true;
    }
#endif
    const Key digest = hmac(key.data(), key.size(), datagram, size - TAG_LENGTH);
    if (!sameTag(digest.data(), tag)) return false;
    // This also permits opening a datagram stored in the output vector.
    Bytes plaintext(body, tag);
    payload.swap(plaintext);
    return true;
}
}
}
