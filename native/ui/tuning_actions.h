/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "curve_planner.h"
#include "headroom_state.h"
#include "steady_clock.h"
#include <drutacore/drutacore.h>
#include <memory>
#include <string>
#include <vector>

namespace druta::ui {
struct LiveData;
// Only the V/F curve is required. Every other step stands alone: one that this
// card does not offer has no target here and is listed in `unavailable`.
struct MaxItPlan {
    struct Unavailable { std::string step, why; };
    uint32_t fan_percent = 0, board_mw = 0;
    bool curve = false, boost = false, hold = false;
    std::vector<Unavailable> unavailable;
    // board_note names where board_mw came from: the XOC limit, the normal
    // maximum, or a configured request kept because it is already higher.
    // reason refuses the whole action.
    std::string reason, fan_range_note, board_note;
    bool ready() const { return curve && reason.empty(); }
};
MaxItPlan discover_max_it(const LiveData& live, const dc_fan_state& fans, const dc_fan_capabilities& fan_caps,
                          const dc_capabilities* static_caps, uint32_t board_target_mw, bool curve_planner_available);
struct TuningApi {
    decltype(&dc_gpu_lock) lock = nullptr;
    decltype(&dc_gpu_unlock) unlock = nullptr;
    decltype(&dc_gpu_identity_get) identity = nullptr;
    decltype(&dc_gpu_vf_lock_status) vf_status = nullptr;
    decltype(&dc_gpu_clk_lock_status) clock_status = nullptr;
    decltype(&dc_gpu_vf_lock_set) vf_set = nullptr;
    decltype(&dc_gpu_vf_lock_clear) vf_clear = nullptr;
    decltype(&dc_gpu_vf_lock_recovery_pending) recovery_pending = nullptr;
    decltype(&dc_gpu_vf_lock_recover) recover = nullptr;
    decltype(&dc_rails_hold_record_get) headroom_record = nullptr;
    decltype(&dc_rails_hold_apply) headroom_apply = nullptr;
    decltype(&dc_rails_hold_restore) headroom_restore = nullptr;
    decltype(&dc_rails_hold_live_ok) headroom_live = nullptr;
    decltype(&dc_rails_hold_overwritten) headroom_overwritten = nullptr;
    decltype(&dc_rails_limits) limits = nullptr;
    decltype(&dc_rails_initial_get) initial_get = nullptr;
    decltype(&dc_rails_initial_set) initial_set = nullptr;
    // Unset: raises are not tracked across a crash (tests, tools and headless runs).
    std::shared_ptr<HeadroomMarkers> markers;
    // For a steady clock, with limits, initial_get and initial_set. Without records it is not offered.
    decltype(&dc_gpu_vf_delta_snapshot) snapshot = nullptr;
    decltype(&dc_gpu_vf_deltas_apply) apply_deltas = nullptr;
    decltype(&dc_rails_set_limits_raw) set_limits = nullptr;
    std::shared_ptr<SteadyRecords> steady;
};
struct TuningResult { bool ok = false; bool may_have_changed = false; std::string message; };
enum class HeadroomApplyOutcome { unverified, skipped_before_writer, no_set_issued, already_sufficient, request_verified };
struct HeadroomApplyEvidence {
    HeadroomApplyOutcome outcome = HeadroomApplyOutcome::unverified;
    uint32_t target_uv = 0;
    double margin_mv = 0;
    std::string detail;
    std::vector<std::string> last_writer_observations;
};
struct TuningState {
    bool owned = false, confirmed = false, headroom = false, recovery = false, tripped = false;
    uint32_t domain = 0, voltage_uv = 0;
    // Last apply on this open handle. Release and Undo only change current ownership.
    std::shared_ptr<const HeadroomApplyEvidence> last_headroom_apply;
    HeadroomMarkerStatus marker;
    // The hold of Boost Lock+ at the highest curve point up to this voltage; 0 for every other hold.
    double max_point_cap_mv = 0;
    bool yielded = false;  // that hold is released for another write and may be taken again up to the same voltage
    // The flat curve and the voltage floor of a steady clock are on the card, beside the hold or left over from it.
    bool steady = false;
    double steady_mhz = 0;
    // The hold of Boost Lock+ keeps the clock steady, also while it makes way, until it is released for good.
    bool steady_kept = false;
    bool maintenance_needed() const { return owned || headroom || recovery || steady; }
    // It makes way by itself for writes that can move the held point.
    bool yields() const { return owned && max_point_cap_mv > 0 && !headroom && !recovery; }
};
// Writes that can move a held V/F point or its voltage headroom (boost, core and
// clock-domain offsets, voltage offsets, rail limits, the V/F curve, voltage
// tables and limits) wait until the hold is released. Board power, power
// policies, fan and memory offset do not, and stay available during a hold.
// The hold of Boost Lock+ blocks none of them.
inline const char* hold_write_blocker(const TuningState& tuning) {
    return tuning.maintenance_needed() && !tuning.yields()
        ? "Release the V/F hold first. This write can move the held point or its voltage headroom."
        : nullptr;
}
// One instance per opened handle. The caller must serialize calls and keep this object
// alive while state().owned, state().headroom or state().recovery is true.
class TuningActions {
public:
    TuningActions(TuningApi api, dc_gpu* gpu, const dc_gpu_identity& identity);
    CurvePlan prepare_max(const PlannerApi& api, CurvePlanRequest request, bool step_measured) const;
    TuningResult hold(uint32_t domain, uint32_t voltage_uv, bool headroom, double margin_mv, bool xoc,
                      bool allow_skipped_headroom = false);
    TuningResult maintain(); // minimal read/restore work even when the UI is paused
    TuningResult release();
    // For Boost Lock+: marks the confirmed hold as the one at the highest point up to cap_mv, and
    // releases that hold for another write, after which it may be taken again.
    void mark_max_point(double cap_mv) { state_.max_point_cap_mv = state_.owned ? cap_mv : 0; }
    void mark_steady(bool kept) { state_.steady_kept = kept; }
    TuningResult yield();
    // After a temporary hold for something else: the hold that had made way for it may be taken again.
    void resume_yield(const TuningState& before) {
        if (!before.yielded || state_.owned || state_.headroom || state_.recovery) return;
        state_.yielded = true; state_.max_point_cap_mv = before.max_point_cap_mv; state_.steady_kept = before.steady_kept;
    }
    // The user set the voltage limit anew: the hold that made way may follow it.
    void follow_limit() { if (state_.yielded) state_.max_point_cap_mv = 0; }
    // A steady clock, in this order: the flat curve, the hold, the floor. The caller releases after a
    // failure; releasing and yielding take all three off again.
    TuningResult flatten(const SteadyPlan& plan);
    TuningResult raise_floor();
    // What another running window keeps on this card for its steady clock.
    std::optional<SteadyPlan> steady_elsewhere() const;
    // Once after opening: takes off what a session that did not end normally left behind.
    TuningResult recover_steady();
    // That could not be taken off yet. Its record stays for the next start, so closing need not wait for it.
    bool left_behind() const { return left_behind_; }
    // The user's own requests, for a read of the card that includes those of the steady clock.
    // others: also without those of another window, for what is saved or taken for the starting value.
    void without_steady(std::vector<dc_vf_point>& points, uint32_t freq_div, bool others = false) const;
    void without_steady(dc_vf_delta_snapshot& curve) const;  // always with others
    int32_t without_steady(uint32_t rail, uint32_t field, int32_t request_uv, bool others = false) const;
    // Python restore_raised_limits_now: takes this session's headroom raise off
    // on the user's request, with one bounded retry; a hold stays in force.
    TuningResult restore_raised();
    // After a rail read: what a marker left for this card means. True when it changed the captured
    // starting limits, which another running window's raise had been taken for.
    bool check_marker();
    // The user's answer to an earlier session's raise that is still on the card: leave it.
    TuningResult keep_raised();
    TuningState state() const { auto state = state_; state.marker = watch_.status; return state; }
private:
    TuningResult release_owned(bool* lock_released = nullptr);
    TuningResult release_lock();
    TuningResult maintain_lock();
    std::optional<int32_t> floor_request();
    bool write_floor(int32_t request_uv);
    bool curve_requests(std::vector<std::optional<int64_t>>& now);
    bool correct_initial(const SteadyPlan& plan);
    bool adopt_steady_prior();
    bool drop_floor(bool& changed);
    bool drop_curve(bool& changed);
    bool identity_ok();
    bool record(dc_rails_hold_record& out);
    bool restore_headroom(std::string& why, std::string* restored = nullptr);
    bool adopt_foreign_priors();
    TuningApi api_; dc_gpu* gpu_; dc_gpu_identity identity_; TuningState state_{};
    HeadroomWatch watch_;
    std::optional<SteadyPlan> steady_;
    bool curve_left_ = false, floor_left_ = false, left_behind_ = false;
};
}
