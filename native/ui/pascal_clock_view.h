// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "pascal_clock_table.h"

namespace druta::ui {

struct PascalClockApply {
    std::vector<PascalClockEdit> edits;
    bool arm_safe_mode = false;
};

struct PascalClockViewState {
    uint64_t generation = 0;
    int selected_pstate = 0;
    int selected_limit = -1;
    int selected_step = -1;
    int selected_timing = -1;
    std::vector<PascalClockEdit> drafts;
    bool reviewing = false;
    bool arm_safe_mode = false;
    bool view_recovery_script_requested = false;
    unsigned automatic_reads = 0;

    void sync(uint64_t next_generation);
    void stage(const PascalClockField& field, int raw_value);
    void discard();
    bool current(const PascalClockTable* table) const;
    // With the table: a Pascal maximum for all states counts too, because it raises the same clocks.
    bool has_ratio_edit(const PascalClockTable* table = nullptr) const;
    PascalClockApply confirm(const PascalClockTable* table, bool enabled);
};

bool has_writable_pascal_clock(const PascalClockTable* table, PascalClockDomain domain);
bool has_firmware_group(const PascalClockTable* table, FirmwareGroup group);

struct PascalClockReference {
    double peak_mhz, point_mv, ceiling_mv;
    bool staged = false;
};

// Most clocks use doubled MHz in the image. Ratios use whole percent. Limits read in W, A and mV.
double pascal_clock_display_value(const PascalClockField& field, int raw);
int pascal_clock_raw_value(const PascalClockField& field, double displayed);

// Draws one group of the table, or all of them. Every group shares the drafts and one Apply.
// Says how far the driver can raise the core voltage, if the BIOS tells.
void draw_regulator_top(const PascalClockTable* table);
// One line for each change, from the table's value to the new one.
void draw_pascal_clock_changes(const PascalClockTable& table, const std::vector<PascalClockEdit>& edits,
                               const std::optional<PascalClockReference>& reference = {});
PascalClockApply draw_pascal_clock_sliders(PascalClockViewState& state, const PascalClockTable* table,
                                          uint64_t generation, bool edit_enabled, bool apply_enabled,
                                          const std::optional<PascalClockReference>& reference = {},
                                          std::optional<FirmwareGroup> group = {});
}
