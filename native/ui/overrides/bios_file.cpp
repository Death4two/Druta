// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "bios_file.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "bios_fields.h"

namespace druta::ui::overrides {
namespace {

constexpr std::size_t kBlock = 512, kMostImages = 16;

bool text_at(const Bytes& bytes, std::size_t at, const char* text) {
    return at + 4 <= bytes.size() && std::memcmp(bytes.data() + at, text, 4) == 0;
}

// The end of the images that begin at start, or 0 when they are not a complete chain.
std::size_t chain_end(const Bytes& file, std::size_t start) {
    std::size_t at = start;
    for (std::size_t i = 0; i < kMostImages; ++i) {
        if (at + 26 > file.size()) return 0;
        const bool pci = file[at] == 0x55 && file[at + 1] == 0xAA, npds = file[at] == 'V' && file[at + 1] == 'N';
        const std::size_t header = at + u16(file, at + 24);
        if ((!pci && !npds) || header + 24 > file.size() || !text_at(file, header, pci ? "PCIR" : "NPDS")) return 0;
        std::size_t size = u16(file, header + 16) * kBlock;
        bool last = file[header + 21] >> 7;
        // NVIDIA's extension counts the images behind those the PCI header knows of.
        const std::size_t extension = (header + u16(file, header + 10) + 15) / 16 * 16;
        if (text_at(file, extension, "NPDE") && extension + 11 <= file.size()) {
            size = u16(file, extension + 8) * kBlock;
            last = file[extension + 10] >> 7;
        }
        if (!size || header + 24 > at + size || size > file.size() - at) return 0;
        const bool summed = pci && (file[header + 20] == 0 || file[header + 20] == 3);
        if (summed) {
            std::uint8_t sum = 0;
            for (std::size_t j = at; j < at + size; ++j) sum = static_cast<std::uint8_t>(sum + file[j]);
            if (sum) fail("The BIOS file is damaged: a checksum in it is wrong");
        }
        at += size;
        if (last) return at;
    }
    return 0;
}
bool begins_legacy_image(const Bytes& file, std::size_t at) {
    if (file[at] != 0x55 || file[at + 1] != 0xAA) return false;
    const std::size_t header = at + u16(file, at + 24);
    return header + 24 <= file.size() && text_at(file, header, "PCIR") && file[header + 20] == 0 &&
           u16(file, header + 4) == 0x10DE;
}
std::string version_of(const BiosImage& image) {
    char text[16];
    const std::uint32_t v = image.version();
    std::snprintf(text, sizeof(text), "%02X.%02X.%02X.%02X.%02X", v >> 24, v >> 16 & 0xFF, v >> 8 & 0xFF, v & 0xFF,
                  image.oem_revision() & 0xFFu);
    return text;
}

}  // namespace

Bytes bios_file_image(const Bytes& file) {
    require(file.size() <= kBiosFileBytes, "The BIOS file is too large");
    Bytes found;
    for (std::size_t at = 0; at + 26 <= file.size();) {
        const std::size_t end = begins_legacy_image(file, at) ? chain_end(file, at) : 0;
        if (!end) {
            at += kBlock;
            continue;
        }
        Bytes image(file.begin() + static_cast<std::ptrdiff_t>(at), file.begin() + static_cast<std::ptrdiff_t>(end));
        require(found.empty() || found == image, "The BIOS file contains two different BIOS images");
        found = std::move(image);
        at = end;
    }
    require(!found.empty(), "The file contains no complete NVIDIA BIOS");
    return found;
}

Bytes read_bios_file(const std::string& path) {
    const auto name = std::filesystem::u8path(path);
    std::error_code error;
    const auto size = std::filesystem::file_size(name, error);
    require(!error, "The BIOS file could not be read");
    require(size <= kBiosFileBytes, "The BIOS file is too large");
    Bytes bytes(static_cast<std::size_t>(size));
    std::ifstream file(name, std::ios::binary);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(!file.fail() && file.gcount() == static_cast<std::streamsize>(bytes.size()),
            "The BIOS file could not be read");
    return bios_file_image(bytes);
}

bool is_start_of(const Bytes& running, const Bytes& file) {
    return !running.empty() && running.size() <= file.size() && std::equal(running.begin(), running.end(), file.begin());
}

void check_bios_file(const Bytes& running, const Bytes& file, bool allow_different) {
    const BiosImage now(running);
    require(now.has_objects(), "Loading a BIOS file is available for RTX 50 cards only", Fault::unsupported);
    const BiosImage next(file);
    require(next.has_objects() && next.legacy().device == now.legacy().device,
            "The BIOS file belongs to another GPU type");
    require(!inspect_bios(file).at("fields").empty(), "The BIOS file has no settings that Druta understands");
    if (allow_different) return;
    require(is_start_of(running, file),
            "The BIOS file differs from the BIOS of this card. Allow a different BIOS if you want to use it");
}

Json describe_bios_file(const Bytes& running, const Bytes& file) {
    return {{"sha256", sha256(file)},
            {"byte_count", file.size()},
            {"version", version_of(BiosImage(file))},
            {"running_version", version_of(BiosImage(running))}};
}

}  // namespace druta::ui::overrides
