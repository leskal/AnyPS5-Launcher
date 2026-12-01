#include "core/PkgCrypto.hpp"

#include <algorithm>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#define LAUNCHER_AESNI 1
#include <immintrin.h>
#endif

extern "C" {
#include <sha_256.h>
}

#include "core/Aes.hpp"

namespace launcher {

Digest Sha256(std::span<const std::uint8_t> data) {
    Digest digest{};
    calc_sha_256(digest.data(), data.data(), data.size());
    return digest;
}

Digest HmacSha256(std::span<const std::uint8_t> key, std::span<const std::uint8_t> data) {
    std::array<std::uint8_t, 64> block{};
    if (key.size() > block.size()) {
        const auto hashed = Sha256(key);
        std::copy(hashed.begin(), hashed.end(), block.begin());
    } else {
        std::copy(key.begin(), key.end(), block.begin());
    }
    std::array<std::uint8_t, 64> inner{}, outer{};
    for (std::size_t i = 0; i < block.size(); ++i) {
        inner[i] = static_cast<std::uint8_t>(block[i] ^ 0x36);
        outer[i] = static_cast<std::uint8_t>(block[i] ^ 0x5c);
    }
    Digest innerHash{};
    Sha_256 sha{};
    sha_256_init(&sha, innerHash.data());
    sha_256_write(&sha, inner.data(), inner.size());
    sha_256_write(&sha, data.data(), data.size());
    sha_256_close(&sha);
    Digest result{};
    sha_256_init(&sha, result.data());
    sha_256_write(&sha, outer.data(), outer.size());
    sha_256_write(&sha, innerHash.data(), innerHash.size());
    sha_256_close(&sha);
    return result;
}

void AesCbcDecrypt(std::span<std::uint8_t> data, std::span<const std::uint8_t, 16> key, std::span<const std::uint8_t, 16> iv) {
    const Aes128 aes(key);
    std::array<std::uint8_t, 16> previous{};
    std::copy(iv.begin(), iv.end(), previous.begin());
    for (std::size_t at = 0; at + 16 <= data.size(); at += 16) {
        std::array<std::uint8_t, 16> cipher{};
        std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(at), 16, cipher.begin());
        const auto plain = aes.DecryptBlock(cipher);
        for (std::size_t i = 0; i < 16; ++i) data[at + i] = static_cast<std::uint8_t>(plain[i] ^ previous[i]);
        previous = cipher;
    }
}

// ---- XTS ----

namespace {

// Multiplies the tweak by x in GF(2^128), as XTS does from one block to the next.
inline void NextTweak(std::uint64_t& low, std::uint64_t& high) {
    const std::uint64_t carry = high >> 63;
    high = (high << 1) | (low >> 63);
    low = (low << 1) ^ (carry * 0x87);
}

inline std::uint64_t Load64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | p[i];
    return value;
}

inline void Store64(std::uint8_t* p, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(value >> (8 * i));
}

#ifdef LAUNCHER_AESNI
bool HasAesNi() {
#if defined(__GNUC__)
    static const bool has = __builtin_cpu_supports("aes") && __builtin_cpu_supports("sse4.1");
    return has;
#else
    return false;
#endif
}

template <int Rcon>
__attribute__((target("aes,sse4.1"))) __m128i ExpandStep(__m128i key) {
    __m128i assist = _mm_aeskeygenassist_si128(key, Rcon);
    assist = _mm_shuffle_epi32(assist, 0xff);
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    return _mm_xor_si128(key, assist);
}

__attribute__((target("aes,sse4.1"))) void ExpandKey(const std::uint8_t* key, __m128i* rounds) {
    rounds[0] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(key));
    rounds[1] = ExpandStep<0x01>(rounds[0]);
    rounds[2] = ExpandStep<0x02>(rounds[1]);
    rounds[3] = ExpandStep<0x04>(rounds[2]);
    rounds[4] = ExpandStep<0x08>(rounds[3]);
    rounds[5] = ExpandStep<0x10>(rounds[4]);
    rounds[6] = ExpandStep<0x20>(rounds[5]);
    rounds[7] = ExpandStep<0x40>(rounds[6]);
    rounds[8] = ExpandStep<0x80>(rounds[7]);
    rounds[9] = ExpandStep<0x1b>(rounds[8]);
    rounds[10] = ExpandStep<0x36>(rounds[9]);
}
#endif

}

struct XtsDecryptor::Keys {
    bool hardware = false;
#ifdef LAUNCHER_AESNI
    alignas(16) __m128i encrypt[11];  // the tweak key, for encrypting
    alignas(16) __m128i decrypt[11];  // the data key, for decrypting
#endif
    std::optional<Aes128> data;
    std::optional<Aes128> tweak;
};

#ifdef LAUNCHER_AESNI
namespace {

__attribute__((target("aes,sse4.1"))) void PrepareHardware(XtsDecryptor::Keys& keys, const std::uint8_t* dataKey, const std::uint8_t* tweakKey);

}
#endif

XtsDecryptor::XtsDecryptor(std::span<const std::uint8_t, 16> dataKey, std::span<const std::uint8_t, 16> tweakKey) : keys_(new Keys) {
#ifdef LAUNCHER_AESNI
    if (HasAesNi()) {
        keys_->hardware = true;
        PrepareHardware(*keys_, dataKey.data(), tweakKey.data());
        return;
    }
#endif
    keys_->data.emplace(dataKey);
    keys_->tweak.emplace(tweakKey);
}

XtsDecryptor::~XtsDecryptor() { delete keys_; }

#ifdef LAUNCHER_AESNI
namespace {

__attribute__((target("aes,sse4.1"))) void PrepareHardware(XtsDecryptor::Keys& keys, const std::uint8_t* dataKey, const std::uint8_t* tweakKey) {
    ExpandKey(tweakKey, keys.encrypt);
    __m128i data[11];
    ExpandKey(dataKey, data);
    // The equivalent inverse cipher: the round keys reversed, the middle ones through InvMixColumns.
    keys.decrypt[0] = data[10];
    for (int i = 1; i < 10; ++i) keys.decrypt[i] = _mm_aesimc_si128(data[10 - i]);
    keys.decrypt[10] = data[0];
}

__attribute__((target("aes,sse4.1"))) void DecryptHardware(const XtsDecryptor::Keys& keys, std::uint8_t* sector, std::size_t size, std::uint64_t number) {
    __m128i tweak = _mm_set_epi64x(0, static_cast<long long>(number));
    tweak = _mm_xor_si128(tweak, keys.encrypt[0]);
    for (int i = 1; i < 10; ++i) tweak = _mm_aesenc_si128(tweak, keys.encrypt[i]);
    tweak = _mm_aesenclast_si128(tweak, keys.encrypt[10]);
    alignas(16) std::uint64_t parts[2];
    _mm_store_si128(reinterpret_cast<__m128i*>(parts), tweak);
    std::uint64_t low = parts[0], high = parts[1];
    for (std::size_t at = 0; at + 16 <= size; at += 16) {
        const __m128i mask = _mm_set_epi64x(static_cast<long long>(high), static_cast<long long>(low));
        __m128i block = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(sector + at)), mask);
        block = _mm_xor_si128(block, keys.decrypt[0]);
        for (int i = 1; i < 10; ++i) block = _mm_aesdec_si128(block, keys.decrypt[i]);
        block = _mm_aesdeclast_si128(block, keys.decrypt[10]);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(sector + at), _mm_xor_si128(block, mask));
        NextTweak(low, high);
    }
}

}
#endif

void XtsDecryptor::DecryptSector(std::span<std::uint8_t> sector, std::uint64_t number) const {
#ifdef LAUNCHER_AESNI
    if (keys_->hardware) {
        DecryptHardware(*keys_, sector.data(), sector.size(), number);
        return;
    }
#endif
    std::array<std::uint8_t, 16> start{};
    Store64(start.data(), number);
    const auto encrypted = keys_->tweak->EncryptBlock(start);
    std::uint64_t low = Load64(encrypted.data()), high = Load64(encrypted.data() + 8);
    for (std::size_t at = 0; at + 16 <= sector.size(); at += 16) {
        std::array<std::uint8_t, 16> mask{}, block{};
        Store64(mask.data(), low);
        Store64(mask.data() + 8, high);
        for (int i = 0; i < 16; ++i) block[i] = static_cast<std::uint8_t>(sector[at + i] ^ mask[i]);
        const auto plain = keys_->data->DecryptBlock(block);
        for (int i = 0; i < 16; ++i) sector[at + i] = static_cast<std::uint8_t>(plain[i] ^ mask[i]);
        NextTweak(low, high);
    }
}

// ---- RSA ----

namespace {

constexpr int Limbs = 64;  // 2048 bits in 32-bit limbs, least significant first
using Number = std::array<std::uint32_t, Limbs>;

Number FromBigEndian(std::span<const std::uint8_t> bytes) {
    Number value{};
    const std::size_t count = std::min<std::size_t>(bytes.size(), Limbs * 4);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t bit = i;  // byte i from the end
        value[bit / 4] |= static_cast<std::uint32_t>(bytes[bytes.size() - 1 - i]) << (8 * (bit % 4));
    }
    return value;
}

std::array<std::uint8_t, 256> ToBigEndian(const Number& value) {
    std::array<std::uint8_t, 256> bytes{};
    for (std::size_t i = 0; i < 256; ++i) bytes[255 - i] = static_cast<std::uint8_t>(value[i / 4] >> (8 * (i % 4)));
    return bytes;
}

bool GreaterOrEqual(const Number& a, const Number& b) {
    for (int i = Limbs - 1; i >= 0; --i) {
        if (a[i] != b[i]) return a[i] > b[i];
    }
    return true;
}

void Subtract(Number& a, const Number& b) {
    std::uint64_t borrow = 0;
    for (int i = 0; i < Limbs; ++i) {
        const std::uint64_t difference = static_cast<std::uint64_t>(a[i]) - b[i] - borrow;
        a[i] = static_cast<std::uint32_t>(difference);
        borrow = (difference >> 63) & 1;
    }
}

// a * b * R^-1 mod n (Montgomery, R = 2^2048).
Number MontgomeryMultiply(const Number& a, const Number& b, const Number& n, std::uint32_t nInverse) {
    std::array<std::uint32_t, Limbs + 2> t{};
    for (int i = 0; i < Limbs; ++i) {
        std::uint64_t carry = 0;
        for (int j = 0; j < Limbs; ++j) {
            const std::uint64_t sum = t[j] + static_cast<std::uint64_t>(a[j]) * b[i] + carry;
            t[j] = static_cast<std::uint32_t>(sum);
            carry = sum >> 32;
        }
        std::uint64_t sum = static_cast<std::uint64_t>(t[Limbs]) + carry;
        t[Limbs] = static_cast<std::uint32_t>(sum);
        t[Limbs + 1] = static_cast<std::uint32_t>(sum >> 32);
        const std::uint32_t m = t[0] * nInverse;
        carry = (static_cast<std::uint64_t>(t[0]) + static_cast<std::uint64_t>(m) * n[0]) >> 32;
        for (int j = 1; j < Limbs; ++j) {
            const std::uint64_t value = t[j] + static_cast<std::uint64_t>(m) * n[j] + carry;
            t[j - 1] = static_cast<std::uint32_t>(value);
            carry = value >> 32;
        }
        sum = static_cast<std::uint64_t>(t[Limbs]) + carry;
        t[Limbs - 1] = static_cast<std::uint32_t>(sum);
        t[Limbs] = t[Limbs + 1] + static_cast<std::uint32_t>(sum >> 32);
    }
    Number result{};
    std::copy_n(t.begin(), Limbs, result.begin());
    if (t[Limbs] != 0 || GreaterOrEqual(result, n)) Subtract(result, n);
    return result;
}

// value * 2 mod n, for value < n.
void DoubleMod(Number& value, const Number& n) {
    std::uint32_t carry = 0;
    for (int i = 0; i < Limbs; ++i) {
        const std::uint32_t next = value[i] >> 31;
        value[i] = (value[i] << 1) | carry;
        carry = next;
    }
    if (carry != 0 || GreaterOrEqual(value, n)) Subtract(value, n);
}

}

std::optional<std::vector<std::uint8_t>> RsaPrivateDecrypt(std::span<const std::uint8_t> cipher, std::span<const std::uint8_t, 256> modulus,
                                                            std::span<const std::uint8_t, 256> privateExponent) {
    if (cipher.size() != 256) return std::nullopt;
    const Number n = FromBigEndian(modulus);
    if ((n[0] & 1) == 0) return std::nullopt;
    Number c = FromBigEndian(cipher);
    if (GreaterOrEqual(c, n)) return std::nullopt;
    // -n^-1 mod 2^32 by Newton's iteration.
    std::uint32_t inverse = 1;
    for (int i = 0; i < 5; ++i) inverse *= 2 - n[0] * inverse;
    const std::uint32_t nInverse = 0u - inverse;
    // R mod n and R^2 mod n by doubling.
    Number r{};
    r[0] = 1;
    for (int i = 0; i < 2048; ++i) DoubleMod(r, n);
    Number r2 = r;
    for (int i = 0; i < 2048; ++i) DoubleMod(r2, n);
    const Number base = MontgomeryMultiply(c, r2, n, nInverse);
    Number result = r;  // 1 in Montgomery form
    bool started = false;
    for (int byte = 0; byte < 256; ++byte) {
        for (int bit = 7; bit >= 0; --bit) {
            if (started) result = MontgomeryMultiply(result, result, n, nInverse);
            if ((privateExponent[static_cast<std::size_t>(byte)] >> bit) & 1) {
                result = MontgomeryMultiply(result, base, n, nInverse);
                started = true;
            }
        }
    }
    Number one{};
    one[0] = 1;
    const auto plain = ToBigEndian(MontgomeryMultiply(result, one, n, nInverse));
    // PKCS #1 v1.5: 00 02, at least eight non-zero bytes, 00, the message.
    if (plain[0] != 0 || plain[1] != 2) return std::nullopt;
    std::size_t at = 2;
    while (at < plain.size() && plain[at] != 0) ++at;
    if (at >= plain.size() || at < 10) return std::nullopt;
    return std::vector<std::uint8_t>(plain.begin() + static_cast<std::ptrdiff_t>(at) + 1, plain.end());
}

}
