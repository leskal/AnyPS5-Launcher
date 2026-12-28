#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// The cryptography packages need: SHA-256, SHA3-256 and HMAC-SHA256 (key derivation), AES-128
// CBC (sealed entries) and XTS (the PFS image), and RSA-2048 decryption with a private
// key (the fake PS4 packages' keys). Written for reading the user's own files: not
// constant-time.

namespace launcher {

using Digest = std::array<std::uint8_t, 32>;

Digest Sha256(std::span<const std::uint8_t> data);

// SHA-256 over data given in pieces (a whole game's files). Uses the CPU's SHA
// instructions when it has them: several times faster, so the disk sets the pace.
class Sha256Stream {
public:
    Sha256Stream();
    void Update(std::span<const std::uint8_t> data);
    Digest Finish();

private:
    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> pending_{};
    std::size_t pendingSize_ = 0;
    std::uint64_t total_ = 0;
};
Digest HmacSha256(std::span<const std::uint8_t> key, std::span<const std::uint8_t> data);

Digest Sha3_256(std::span<const std::uint8_t> data);

// Key number index of a package made with the zero passcode ("000...", the publishing tools'
// default): hash(hash(index, big-endian), hash(content ID padded to 48 bytes), passcode), with
// SHA-256 in PS4 packages and SHA3-256 in PS5 ones.
Digest ZeroPasscodeKey(Digest (*hash)(std::span<const std::uint8_t>), std::string_view contentId, std::uint32_t index);

// How a package lists one of its keys, so that a key can be checked: hash(key) XOR key.
Digest ListedKey(Digest (*hash)(std::span<const std::uint8_t>), const Digest& key);

// The XTS keys of a PFS image from its image key and the superblock's seed: the tweak key, then
// the data key. Newer packages mix the seed in once more.
Digest PfsXtsKeys(const Digest& imageKey, std::span<const std::uint8_t, 16> seed, bool newer);

// AES-128-CBC decryption in place; data's size is a multiple of 16.
void AesCbcDecrypt(std::span<std::uint8_t> data, std::span<const std::uint8_t, 16> key, std::span<const std::uint8_t, 16> iv);

// AES-128-XTS (IEEE 1619) decryption of whole sectors in place. The tweak of a sector is
// its number, little-endian; uses the CPU's AES instructions when it has them.
class XtsDecryptor {
public:
    XtsDecryptor(std::span<const std::uint8_t, 16> dataKey, std::span<const std::uint8_t, 16> tweakKey);
    ~XtsDecryptor();
    XtsDecryptor(const XtsDecryptor&) = delete;
    XtsDecryptor& operator=(const XtsDecryptor&) = delete;

    void DecryptSector(std::span<std::uint8_t> sector, std::uint64_t number) const;

    struct Keys;  // the expanded keys (public only for the implementation's helpers)

private:
    Keys* keys_;
};

// RSA-2048 with a private key, then PKCS #1 v1.5 (type 2) unpadding. Empty when the
// padding is wrong: the data wasn't sealed with this key.
std::optional<std::vector<std::uint8_t>> RsaPrivateDecrypt(std::span<const std::uint8_t> cipher, std::span<const std::uint8_t, 256> modulus,
                                                            std::span<const std::uint8_t, 256> privateExponent);

}
