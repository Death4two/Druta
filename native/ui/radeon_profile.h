/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The settings of one Radeon card as a profile file: what AMD's driver takes, the SOCCLK and FCLK limits, and the
 * voltage regulators. Only what was known when it was saved is in it. */
#pragma once
#include "profile_io.h"
#include "radeon_adl.h"
#include "radeon_regulator.h"

namespace druta::ui {
struct RadeonProfile {
    std::string uuid, slot;
    std::map<int, std::optional<int>> settings;     // by od8 field; no value: the card's default
    std::array<std::optional<SmuLimits>, 2> clocks; // SOCCLK, FCLK
    std::map<Rail, int> offsets;                    // mV
    std::optional<int> current_scale;               // per cent
    std::vector<std::string> incomplete;            // what could not be read then
    bool sets_clocks() const { return clocks[0] || clocks[1]; }
    bool sets_regulators() const { return !offsets.empty() || current_scale; }
};
bool is_radeon_profile(const ProfileJson& document);
ProfileJson radeon_profile_document(const RadeonProfile& profile);
// Throws for anything that is not such a profile. Ranges are the card's matter, not the file's.
RadeonProfile parse_radeon_profile(const ProfileJson& document);
std::vector<std::string> radeon_profile_targets(const RadeonProfile& profile);
// What a saved profile leaves alone, and why. Empty when it has everything.
std::string radeon_profile_note(const RadeonProfile& profile);
}
