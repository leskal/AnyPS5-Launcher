#include "core/PkgCrypto.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#define LAUNCHER_AESNI 1
#include <cpuid.h>
#include <immintrin.h>
#endif

extern "C" {
#include <sha_256.h>
}

#include "core/Aes.hpp"

namespace launcher {

// ---- SHA-256 ----

namespace {

constexpr std::uint32_t RoundConstants[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

inline std::uint32_t Rotate(std::uint32_t value, int bits) {
    return (value >> bits) | (value << (32 - bits));
}

void CompressPlain(std::uint32_t* state, const std::uint8_t* data, std::size_t blocks) {
    for (; blocks > 0; --blocks, data += 64) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (std::uint32_t{data[i * 4]} << 24) | (std::uint32_t{data[i * 4 + 1]} << 16) | (std::uint32_t{data[i * 4 + 2]} << 8) | data[i * 4 + 3];
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = Rotate(w[i - 15], 7) ^ Rotate(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = Rotate(w[i - 2], 17) ^ Rotate(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t t1 = h + (Rotate(e, 6) ^ Rotate(e, 11) ^ Rotate(e, 25)) + ((e & f) ^ (~e & g)) + RoundConstants[i] + w[i];
            const std::uint32_t t2 = (Rotate(a, 2) ^ Rotate(a, 13) ^ Rotate(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }
}

#ifdef LAUNCHER_AESNI
bool HasShaNi() {
    static const bool has = [] {
        unsigned a = 0, b = 0, c = 0, d = 0;
        if (__get_cpuid_count(7, 0, &a, &b, &c, &d) == 0 || (b & (1u << 29)) == 0) return false;  // SHA
        if (__get_cpuid(1, &a, &b, &c, &d) == 0) return false;
        return (c & (1u << 19)) != 0 && (c & (1u << 9)) != 0;  // SSE4.1, SSSE3
    }();
    return has;
}

// The SHA extensions' rounds: the state kept as ABEF and CDGH, four rounds a step.
__attribute__((target("sha,sse4.1,ssse3"))) void CompressShaNi(std::uint32_t* state, const std::uint8_t* data, std::size_t blocks) {
    const __m128i order = _mm_set_epi64x(0x0c0d0e0f08090a0bULL, 0x0405060700010203ULL);
    __m128i swapped = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(state)), 0xB1);  // CDAB
    __m128i cdgh = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(state + 4)), 0x1B);  // EFGH
    __m128i abef = _mm_alignr_epi8(swapped, cdgh, 8);
    cdgh = _mm_blend_epi16(cdgh, swapped, 0xF0);
    for (; blocks > 0; --blocks, data += 64) {
        const __m128i abefStart = abef;
        const __m128i cdghStart = cdgh;
        __m128i w[4];
        for (int i = 0; i < 4; ++i) w[i] = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 16)), order);
        for (int step = 0; step < 16; ++step) {
            __m128i& current = w[step & 3];
            if (step >= 4) {
                // w[step] from the four before it (current still holds w[step - 4]).
                const __m128i previous = w[(step - 1) & 3];
                current = _mm_sha256msg1_epu32(current, w[(step - 3) & 3]);
                current = _mm_add_epi32(current, _mm_alignr_epi8(previous, w[(step - 2) & 3], 4));
                current = _mm_sha256msg2_epu32(current, previous);
            }
            __m128i message = _mm_add_epi32(current, _mm_loadu_si128(reinterpret_cast<const __m128i*>(RoundConstants + step * 4)));
            cdgh = _mm_sha256rnds2_epu32(cdgh, abef, message);
            message = _mm_shuffle_epi32(message, 0x0E);
            abef = _mm_sha256rnds2_epu32(abef, cdgh, message);
        }
        abef = _mm_add_epi32(abef, abefStart);
        cdgh = _mm_add_epi32(cdgh, cdghStart);
    }
    const __m128i feba = _mm_shuffle_epi32(abef, 0x1B);
    const __m128i dchg = _mm_shuffle_epi32(cdgh, 0xB1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(state), _mm_blend_epi16(feba, dchg, 0xF0));          // DCBA
    _mm_storeu_si128(reinterpret_cast<__m128i*>(state + 4), _mm_alignr_epi8(dchg, feba, 8));         // HGFE
}
#endif

void Compress(std::uint32_t* state, const std::uint8_t* data, std::size_t blocks) {
#ifdef LAUNCHER_AESNI
    if (HasShaNi()) {
        CompressShaNi(state, data, blocks);
        return;
    }
#endif
    CompressPlain(state, data, blocks);
}

}

Sha256Stream::Sha256Stream()
    : state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

void Sha256Stream::Update(std::span<const std::uint8_t> data) {
    total_ += data.size();
    if (pendingSize_ > 0) {
        const std::size_t take = std::min(data.size(), pending_.size() - pendingSize_);
        std::copy_n(data.begin(), take, pending_.begin() + static_cast<std::ptrdiff_t>(pendingSize_));
        pendingSize_ += take;
        data = data.subspan(take);
        if (pendingSize_ < pending_.size()) return;
        Compress(state_.data(), pending_.data(), 1);
        pendingSize_ = 0;
    }
    const std::size_t blocks = data.size() / 64;
    if (blocks > 0) Compress(state_.data(), data.data(), blocks);
    data = data.subspan(blocks * 64);
    std::copy(data.begin(), data.end(), pending_.begin());
    pendingSize_ = data.size();
}

Digest Sha256Stream::Finish() {
    const std::uint64_t bits = total_ * 8;
    std::array<std::uint8_t, 72> tail{};
    tail[0] = 0x80;
    const std::size_t padding = (pendingSize_ < 56 ? 56 : 120) - pendingSize_;
    for (int i = 0; i < 8; ++i) tail[padding + i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
    Update(std::span(tail.data(), padding + 8));
    Digest digest{};
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 4; ++j) digest[i * 4 + j] = static_cast<std::uint8_t>(state_[i] >> (24 - 8 * j));
    }
    return digest;
}

Digest Sha256(std::span<const std::uint8_t> data) {
    Sha256Stream stream;
    stream.Update(data);
    return stream.Finish();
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

// ---- package keys ----

Digest Sha3_256(std::span<const std::uint8_t> data) {
    constexpr std::size_t Rate = 136;
    constexpr int Turns[24] = {1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14, 27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44};
    constexpr int Places[24] = {10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4, 15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1};
    std::array<std::uint64_t, 25> state{};
    const auto permute = [&] {
        std::uint8_t feedback = 1;  // makes the round constants
        for (int round = 0; round < 24; ++round) {
            std::uint64_t columns[5];
            for (int x = 0; x < 5; ++x) columns[x] = state[x] ^ state[x + 5] ^ state[x + 10] ^ state[x + 15] ^ state[x + 20];
            for (int i = 0; i < 25; ++i) state[i] ^= columns[(i + 4) % 5] ^ std::rotl(columns[(i % 5 + 1) % 5], 1);
            auto moved = state[1];
            for (int i = 0; i < 24; ++i) moved = std::exchange(state[Places[i]], std::rotl(moved, Turns[i]));
            for (int y = 0; y < 25; y += 5) {
                std::uint64_t row[5];
                std::copy_n(state.begin() + y, 5, row);
                for (int x = 0; x < 5; ++x) state[y + x] = row[x] ^ (~row[(x + 1) % 5] & row[(x + 2) % 5]);
            }
            for (int bit = 0; bit < 7; ++bit) {
                if ((feedback & 1) != 0) state[0] ^= std::uint64_t{1} << ((1 << bit) - 1);
                feedback = static_cast<std::uint8_t>((feedback << 1) ^ ((feedback >> 7) * 0x71));
            }
        }
    };
    const auto mix = [&](std::size_t at, std::uint8_t byte) { state[at / 8] ^= std::uint64_t{byte} << (8 * (at % 8)); };
    std::size_t at = 0;
    for (const auto byte : data) {
        mix(at++, byte);
        if (at == Rate) {
            permute();
            at = 0;
        }
    }
    mix(at, 0x06);
    mix(Rate - 1, 0x80);
    permute();
    Digest digest{};
    for (std::size_t i = 0; i < digest.size(); ++i) digest[i] = static_cast<std::uint8_t>(state[i / 8] >> (8 * (i % 8)));
    return digest;
}

Digest ZeroPasscodeKey(Digest (*hash)(std::span<const std::uint8_t>), std::string_view contentId, std::uint32_t index) {
    std::array<std::uint8_t, 96> data{};
    std::array<std::uint8_t, 4> indexBytes{};
    for (int i = 0; i < 4; ++i) indexBytes[i] = static_cast<std::uint8_t>(index >> (24 - 8 * i));
    const auto first = hash(indexBytes);
    std::array<std::uint8_t, 48> id{};
    std::copy_n(contentId.begin(), std::min(contentId.size(), id.size()), id.begin());
    const auto second = hash(id);
    std::copy(first.begin(), first.end(), data.begin());
    std::copy(second.begin(), second.end(), data.begin() + 32);
    std::fill(data.begin() + 64, data.end(), std::uint8_t{'0'});
    return hash(data);
}

Digest ListedKey(Digest (*hash)(std::span<const std::uint8_t>), const Digest& key) {
    auto listed = hash(key);
    for (std::size_t i = 0; i < listed.size(); ++i) listed[i] ^= key[i];
    return listed;
}

Digest PfsXtsKeys(const Digest& imageKey, std::span<const std::uint8_t, 16> seed, bool newer) {
    std::array<std::uint8_t, 20> data{1, 0, 0, 0};
    std::copy(seed.begin(), seed.end(), data.begin() + 4);
    return HmacSha256(newer ? HmacSha256(imageKey, seed) : imageKey, data);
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
