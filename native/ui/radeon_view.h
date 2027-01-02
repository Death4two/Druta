// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "radeon_backend.h"
#include <array>
#include <map>

namespace druta::ui {
enum class RadeonPart { clocks, fan, fabric, timings, regulators };
struct RadeonClockDraft { double low = 0, high = 0; bool edited = false; };
struct RadeonViewState {
    uint64_t generation = 0;
    std::map<int, int> edits;  // by od8 field: what the user wants instead of the card's value
    std::array<RadeonClockDraft, 2> clocks{};
    std::map<Rail, int> offsets;      // mV
    std::optional<int> current_scale; // per cent
    bool dirty() const { return !edits.empty() || clocks[0].edited || clocks[1].edited || !offsets.empty() || current_scale; }
    void revert() { edits.clear(); clocks = {}; offsets.clear(); current_scale.reset(); }
};
// A new card starts without edits; an edit that the card has now ends.
void sync_radeon_view(RadeonViewState& state, const RadeonData& data, uint64_t generation);
bool radeon_field_in(RadeonPart part, int field);
void edit_radeon(RadeonViewState& state, const RadeonData& data, int field, int value);
// The edits of one part as a request. wrong: why they cannot be sent.
std::vector<RadeonChange> radeon_edits(const RadeonViewState& state, const RadeonData& data, RadeonPart part, std::string& wrong);
// The nearest offset or scale that the regulator takes; the one that it has already ends the edit.
void edit_rail_offset(RadeonViewState& state, const RadeonData& data, Rail rail, int millivolts);
void edit_current_scale(RadeonViewState& state, const RadeonData& data, int percent);
// A limit at the end of the range leaves that side to the card; one above it is asked for as it is.
SmuLimits radeon_clock_edit(const RadeonClockDraft& draft, const SmuRange& range);

struct RadeonViewContext { const RadeonData& data; bool busy = false, unlocked = false, administrator = false; };
struct RadeonViewOutput { std::vector<Command> commands; };
void draw_radeon_part(RadeonViewState& state, const RadeonViewContext& context, RadeonPart part, RadeonViewOutput& out);
}
