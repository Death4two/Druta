// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A complete BIOS file in place of the image on the card. The driver takes it from the registry
// value "vbios"; the image it reports afterwards is the start of that file.
#pragma once

#include <string>

#include "common.h"

namespace druta::ui::overrides {

inline constexpr std::size_t kBiosFileBytes = 16 * 1024 * 1024;

// The PCI images of a saved BIOS, from the legacy image to the one marked as the last, without what
// a flash tool keeps in front of and behind them. Throws Error.
Bytes bios_file_image(const Bytes& file);
// The file as it is on disk, through bios_file_image().
Bytes read_bios_file(const std::string& path);
// Whether file (from bios_file_image) can replace the running image of an RTX 50 card. Another GPU is
// always refused; another version or other contents only without allow_different. Throws Error.
void check_bios_file(const Bytes& running, const Bytes& file, bool allow_different);
// {"sha256", "byte_count", "version" of the file, "running_version"}
Json describe_bios_file(const Bytes& running, const Bytes& file);
// running can be what the driver reports of a file it loaded.
bool is_start_of(const Bytes& running, const Bytes& file);

}  // namespace druta::ui::overrides
