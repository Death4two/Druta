/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backend.h"
#include "frequency_lock_view.h"
#include "timing_model.h"
#include "timing_profile.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace druta::ui {
struct TimingsViewState {
    std::uint64_t generation = 0;
    // Values typed into the table or loaded from a file, not applied yet.
    std::vector<TimingRequest> edits;
    // What the page itself has to say (a file, for example), shown until the
    // next timing action reports its own result.
    std::string notice;
    bool notice_ok = true;
    std::uint64_t notice_revision = 0;
};
struct TimingsViewOutput {
    std::vector<Command> commands;
    std::vector<FrequencyLockIntent> frequency;
    bool choose_driver = false, test_signing_setup = false, save_profile = false, load_profile = false, frequency_locks = false;
};
struct TimingsContext {
    const LiveData& data;
    FrequencyLockViewContext frequency; // also: connected, busy and unlocked
    std::uint64_t generation = 0;
    bool paused = false; // Monitoring is off
    bool adaptive_shown = false; // the adaptive clocking button is on the page already
};
// What keeps the card at P0 now, of the ways Druta can do or see.
enum class TimingP0 { none, legacy, vf_hold, clock_lock, adaptive_off };
TimingP0 timing_p0_method(const LiveData& data);
// Why the table takes no input, as one line for the page. Empty when it does.
std::string timing_table_blocked(const TimingsContext& context);
// Drops edits of another card, and those the card already has.
void sync_timings_view(TimingsViewState& state, const TimingViewData* data, std::uint64_t generation);
void edit_timing(TimingsViewState& state, const TimingSnapshot& snapshot, const std::string& field, std::uint32_t value);
// Puts the values of a file into the table for review; throws when it does not fit this card.
void load_timing_values(TimingsViewState& state, const TimingViewData& data, const ProfileJson& document);
void note_timings(TimingsViewState& state, const TimingViewData* data, std::string message, bool ok);
TimingsViewOutput draw_timings(TimingsViewState& state, const TimingsContext& context);
}
