// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "session.h"
#include <cmath>
#include <cstdint>
#include <optional>
namespace druta::ui {
// Beside Boost Lock+: holds the highest V/F point that the voltage limit allows. The held clock moves
// with the core offset by itself. The hold makes way for writes that could change which point is the
// highest, and is taken again after them, at no more than the voltage limit it was first taken with.
// It ends when it is released, replaced or refused, or the GPU session changes, and never takes the
// place of another lock. A request of its own that failed before it changed anything, or that only
// brings a hold back, is repeated twice. A hold that is still there after a refusal stays as it is.
class MaxClockFollow {
public:
    void start(uint64_t generation) { stop(); wanted_ = true; generation_ = generation; }
    bool wanted() const { return wanted_; }
    // The voltage bound for hold_max_point (0: only the card's limit) when it is to be submitted now.
    // allowed: nothing else is about to write.
    // steady: the setting "Keep clock steady", which a hold that is there takes over.
    // unlocked: the controls. A hold that made way comes back without them, because it also makes way
    // for saving a profile, which they do not lock.
    std::optional<double> due(const SessionSnapshot& s, bool boost_lock, bool allowed, bool steady = false, bool unlocked = true) {
        if (!boost_lock || (wanted_ && s.generation != generation_)) stop();
        if (!boost_lock || !s.data.connected || s.busy || s.opening || s.identity_mismatch) return {};
        if (s.last_action_operation == Command::Operation::hold_max_point && s.completed_actions != answered_) {
            answered_ = s.completed_actions;
            const bool own = wanted_ && baseline_;
            if (s.last_action_ok) { start(s.generation); held_ = true; }
            else if (own && (!s.last_action_may_have_changed || s.data.tuning.yielded) && failures_ < 2) ++failures_;
            else if (own && s.data.tuning.yields()) { refused_ = asked_; failures_ = 0; }
            else if (!s.data.tuning.yields()) stop();
        }
        if (!wanted_) return {};
        if (baseline_) {
            if (s.completed_actions <= *baseline_) return {};
            baseline_.reset();
        }
        if (s.tuning_ownership_uncertain || s.frequency_ownership_uncertain) return {};  // until it can be read
        const auto& tuning = s.data.tuning;
        const auto& f = s.data.frequency;
        if (tuning.yields()) {
            held_ = true;
            if (refused_ != steady) refused_.reset();
            if (tuning.steady == steady || refused_ || !allowed || !unlocked || s.data.curve.empty()) return {};
            asked_ = steady;
            return tuning.max_point_cap_mv;
        }
        if (tuning.steady) return {};  // what is left of it is still being taken off
        const bool taken = tuning.maintenance_needed() || (f.current_known && f.current) || f.ownership.needs_cleanup() || s.data.i2c.clock_owned;
        if (taken || (held_ && !tuning.yielded)) { stop(); return {}; }
        if (!allowed || (!unlocked && !tuning.yielded) || !s.data.hold_available || s.data.curve.empty()) return {};
        asked_ = steady;
        return tuning.yielded ? tuning.max_point_cap_mv : 0.0;
    }
    void submitted(const SessionSnapshot& before) { baseline_ = before.completed_actions; }
private:
    void stop() { wanted_ = held_ = false; failures_ = 0; refused_.reset(); baseline_.reset(); }
    bool wanted_ = false, held_ = false, asked_ = false;
    int failures_ = 0;             // in a row, of requests that changed nothing
    std::optional<bool> refused_;  // the setting that the hold that is there did not take over
    uint64_t generation_ = 0, answered_ = 0;
    std::optional<uint64_t> baseline_;
};
// The curve point that the hold of Boost Lock+ keeps, while it is held.
inline std::optional<dc_vf_point> held_max_point(const LiveData& data) {
    if (data.tuning.yields() && data.tuning.confirmed)
        for (const auto& point : data.curve)
            if (std::llround(point.volt_mv * 1000) == data.tuning.voltage_uv) {
                auto held = point;
                if (data.tuning.steady) held.freq_mhz = data.tuning.steady_mhz;
                return held;
            }
    return {};
}
}
