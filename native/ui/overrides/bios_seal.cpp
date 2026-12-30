// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The checks inside an image that describe its other bytes: the SHA-384 of each object in an
// object directory, the hash of that directory in the header of its image, and the zero byte sum
// of the legacy and EFI images. The signature over the directory hash cannot be made again.
#include <algorithm>
#include <array>
#include <cstring>

#include "bios_fields_internal.h"

namespace druta::ui::overrides {
namespace {

constexpr std::size_t kHash = 48;  // bytes of a SHA-384

// The first 64 bits of the fractional parts of the cube roots of the first 80 primes.
constexpr std::uint64_t kRounds[80] = {
    0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc, 0x3956c25bf348b538,
    0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118, 0xd807aa98a3030242, 0x12835b0145706fbe,
    0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2, 0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235,
    0xc19bf174cf692694, 0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65,
    0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5, 0x983e5152ee66dfab,
    0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4, 0xc6e00bf33da88fc2, 0xd5a79147930aa725,
    0x06ca6351e003826f, 0x142929670a0e6e70, 0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed,
    0x53380d139d95b3df, 0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
    0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30, 0xd192e819d6ef5218,
    0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8, 0x19a4c116b8d2d0c8, 0x1e376c085141ab53,
    0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8, 0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373,
    0x682e6ff3d6b2b8a3, 0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
    0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b, 0xca273eceea26619c,
    0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178, 0x06f067aa72176fba, 0x0a637dc5a2c898a6,
    0x113f9804bef90dae, 0x1b710b35131c471b, 0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc,
    0x431d67c49c100d4c, 0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817};

std::uint64_t turn(std::uint64_t value, int by) { return value >> by | value << (64 - by); }

}  // namespace

Bytes sha384(const std::uint8_t* data, std::size_t size) {
    std::array<std::uint64_t, 8> state{0xcbbb9d5dc1059ed8, 0x629a292a367cd507, 0x9159015a3070dd17, 0x152fecd8f70e5939,
                                       0x67332667ffc00b31, 0x8eb44a8768581511, 0xdb0c2e0d64f98fa7, 0x47b5481dbefa4fa4};
    const std::size_t blocks = (size + 17 + 127) / 128;
    for (std::size_t block = 0; block < blocks; ++block) {
        std::uint8_t bytes[128] = {};
        const std::size_t start = block * 128;
        if (start < size) std::memcpy(bytes, data + start, std::min<std::size_t>(128, size - start));
        if (start <= size && size < start + 128) bytes[size - start] = 0x80;
        if (block + 1 == blocks)
            for (int i = 0; i < 8; ++i) bytes[127 - i] = static_cast<std::uint8_t>(std::uint64_t{size} * 8 >> (8 * i));
        std::uint64_t w[80];
        for (int i = 0; i < 80; ++i) {
            if (i < 16) {
                w[i] = 0;
                for (int j = 0; j < 8; ++j) w[i] = w[i] << 8 | bytes[8 * i + j];
                continue;
            }
            const std::uint64_t a = w[i - 15], b = w[i - 2];
            w[i] = w[i - 16] + (turn(a, 1) ^ turn(a, 8) ^ a >> 7) + w[i - 7] + (turn(b, 19) ^ turn(b, 61) ^ b >> 6);
        }
        auto [a, b, c, d, e, f, g, h] = state;
        for (int i = 0; i < 80; ++i) {
            const std::uint64_t one =
                h + (turn(e, 14) ^ turn(e, 18) ^ turn(e, 41)) + ((e & f) ^ (~e & g)) + kRounds[i] + w[i];
            const std::uint64_t two = (turn(a, 28) ^ turn(a, 34) ^ turn(a, 39)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g, g = f, f = e, e = d + one, d = c, c = b, b = a, a = one + two;
        }
        const std::uint64_t mixed[] = {a, b, c, d, e, f, g, h};
        for (int i = 0; i < 8; ++i) state[static_cast<std::size_t>(i)] += mixed[i];
    }
    Bytes digest(kHash);
    for (std::size_t i = 0; i < kHash; ++i) digest[i] = static_cast<std::uint8_t>(state[i / 8] >> (56 - 8 * (i % 8)));
    return digest;
}

Bytes seal_bios(const BiosImage& before, Bytes image) {
    const Bytes& old = before.bytes();
    require(old.size() == image.size(), "The edited BIOS image has another size", Fault::malformed);
    const auto differs = [&](std::size_t at, std::size_t size) {
        return !std::equal(old.begin() + static_cast<std::ptrdiff_t>(at),
                           old.begin() + static_cast<std::ptrdiff_t>(at + size),
                           image.begin() + static_cast<std::ptrdiff_t>(at));
    };
    const auto put = [&](std::size_t at, const Bytes& bytes) {
        std::copy(bytes.begin(), bytes.end(), image.begin() + static_cast<std::ptrdiff_t>(at));
    };
    // An image with a signed directory has the signature block at 498, the hash of the directory at
    // 521 and the directory at 1114.
    constexpr std::size_t kMark = 498, kDirectoryHash = 521, kDirectory = 1114, kHeader = 16, kEntry = 60;
    for (const PciImage& one : before.images()) {
        const std::size_t start = one.start + kDirectory;
        if (one.npds || start + kHeader > image.size() || u16(image, one.start + kMark) != 0x6810 ||
            u32(image, start) != 3 || u32(image, start + 4) != kHeader)
            continue;
        const std::size_t count = u32(image, start + 8);
        if (count > (image.size() - start - kHeader) / kEntry) continue;
        const std::size_t data = start + kHeader + kEntry * count;
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t entry = start + kHeader + kEntry * i, at = data + u32(image, entry + 4),
                              size = u32(image, entry + 8);
            // An object behind the end of the capture cannot have changed.
            if (!size || at > image.size() || size > image.size() - at || !differs(at, size)) continue;
            put(entry + 12, sha384(image.data() + at, size));
        }
        if (differs(start, data - start)) put(one.start + kDirectoryHash, sha384(image.data() + start, data - start));
    }
    for (const PciImage& one : before.images()) {
        if (one.npds || !one.complete || (one.type != 0 && one.type != 3)) continue;
        const auto sum = [&](const Bytes& bytes) {
            std::uint8_t total = 0;
            for (std::size_t i = one.start; i < one.end(); ++i) total = static_cast<std::uint8_t>(total + bytes[i]);
            return total;
        };
        if (sum(old) == 0) image[one.end() - 1] = static_cast<std::uint8_t>(image[one.end() - 1] - sum(image));
    }
    return image;
}

}  // namespace druta::ui::overrides
