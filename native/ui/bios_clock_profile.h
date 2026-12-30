// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "pascal_clock_table.h"
#include "profile_io.h"
#include <optional>
#include <string>
#include <vector>
namespace druta::ui {
struct PowerWeightReceipt;
inline constexpr const char* bios_clock_target = "clock:bios";

// One BIOS clock, power or voltage value that differs from the card's original BIOS.
struct BiosClockValue {
    PascalClockDomain domain;
    int pstate;
    PascalClockKind kind;
    int value;
};
using BiosClockValues = std::vector<BiosClockValue>;

// The key "bios_clocks" of a full tune. An empty list means the original BIOS values.
ProfileJson encode_bios_clocks(const BiosClockValues&);
BiosClockValues parse_bios_clocks(const ProfileJson&);
// The values that a saved change sets. Memory timings are not part of a profile.
BiosClockValues changed_bios_clocks(const PowerWeightReceipt&);
bool same_bios_clocks(const BiosClockValues&, const BiosClockValues&);
// What a profile or collection asks for; none when it says nothing about the BIOS or that part is not selected.
std::optional<BiosClockValues> profile_bios_clocks(const ProfileJson& document);

struct BiosClockPlan {
    std::vector<PascalClockEdit> edits;  // from the running BIOS to the profile
    bool restore = false;                // the whole saved change goes
    std::string problem;                 // why the profile's values cannot be set
};
// `active` is the card's saved BIOS change, `verified` the id of the one that the table was read under.
BiosClockPlan plan_bios_clocks(const BiosClockValues& wanted, const PascalClockTable&,
                               const PowerWeightReceipt* active, const std::string& verified);

// The rest of a profile, kept while the driver restarts for its BIOS clocks.
struct BiosClockResume {
    std::string receipt, uuid, slot;
    std::string id, name;   // the selection in the profile bar
    bool toolbar = false;
    bool restore = false;
    ProfileJson document;
};
void write_bios_clock_resume(const std::wstring& path, const BiosClockResume&);
// Removes the file first, so that a profile is continued once at most. None when there is no usable file.
std::optional<BiosClockResume> take_bios_clock_resume(const std::wstring& path);
}
