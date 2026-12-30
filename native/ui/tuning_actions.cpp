/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "tuning_actions.h"
#include "backend.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace druta::ui {
namespace {
struct Unlock { TuningApi& api; dc_gpu* gpu; ~Unlock() { api.unlock(gpu); } };
bool same(const dc_gpu_identity& a, const dc_gpu_identity& b) {
    return a.slot[0] && (b.nvapi_ok || b.nvml_ok) && !a.pairing_error[0] && !b.pairing_error[0] &&
        std::strcmp(a.slot, b.slot) == 0 && std::strcmp(a.uuid, b.uuid) == 0 &&
        a.nvapi_selected == b.nvapi_selected && a.nvml_selected == b.nvml_selected &&
        a.nvapi_handle == b.nvapi_handle && a.nvapi_devid == b.nvapi_devid &&
        a.nvapi_subsys == b.nvapi_subsys && a.nvml_has_devid == b.nvml_has_devid &&
        a.nvml_devid == b.nvml_devid && a.nvml_subsys == b.nvml_subsys;
}
}
namespace {
// The highest duty every fan accepts, or 0 with the reason.
uint32_t max_it_fan(const LiveData& live, const dc_fan_state& fans, const dc_fan_capabilities& fan_caps, std::string& why) {
    const auto& fan = live.controls[static_cast<size_t>(ControlId::fan)];
    if (fan.availability != Availability::available || !fan.writable || !fans.count ||
        fans.count > std::size(fans.fans) || !fan_caps.manual) {
        why = "Manual fan control and a readable starting fan policy are required.";
        return 0;
    }
    auto low = fan_caps.min, high = fan_caps.max;
    for (uint32_t i = 0; i < fans.count; ++i) {
        const auto& row = fans.fans[i];
        low = std::max(low, row.min); high = std::min(high, row.max);
        if ((row.manual != 0 && row.manual != 1) || row.level > 100 ||
            (row.manual && (row.level < row.min || row.level > row.max)) ||
            (!row.manual && (!fan_caps.automatic || row.policy != row.default_policy))) {
            why = "The current fan policy cannot be restored after Max it.";
            return 0;
        }
    }
    if (low > high || !high || high > 100) {
        why = "The fans have no common, valid manual duty range.";
        return 0;
    }
    return high;
}
}
MaxItPlan discover_max_it(const LiveData& live, const dc_fan_state& fans, const dc_fan_capabilities& fan_caps,
                          const dc_capabilities* static_caps, uint32_t board_target_mw, bool curve_planner_available) {
    MaxItPlan plan;
    std::string why;
    const auto& power = live.controls[static_cast<size_t>(ControlId::power)];
    const auto& boost = live.controls[static_cast<size_t>(ControlId::boost)];
    if (const auto high = max_it_fan(live, fans, fan_caps, why)) {
        plan.fan_percent = high;
        const auto native_source = [](const char (&source)[16]) {
            return std::strncmp(source, "nvapi_cooler", sizeof(source)) == 0 ||
                   std::strncmp(source, "nvapi_client", sizeof(source)) == 0;
        };
        const uint32_t range_flags = DC_C_FAN_MIN | DC_C_FAN_MAX;
        if (native_source(fans.source) || (native_source(fan_caps.source) && fan_caps.max == high))
            plan.fan_range_note = "The cooler reports per-fan duty limits.";
        else if (static_caps && (static_caps->present & range_flags) == range_flags &&
                 static_caps->fan_min <= high && static_caps->fan_max == high)
            plan.fan_range_note = "The adapter reports the manual duty range.";
        else
            plan.fan_range_note = "The hardware duty range is unconfirmed. The fan request may use the backend default.";
    } else plan.unavailable.push_back({"Fan", why});
    const uint32_t board_mw = board_target_mw == UINT32_MAX ? 0 : board_target_mw;
    // A target equal to the current request writes nothing, so only a write is range-checked.
    if (!board_mw) plan.unavailable.push_back({"Board power", "The board power maximum could not be read."});
    else if (power.availability != Availability::available || !power.writable || !power.current ||
             (std::llround(*power.current * 1000) != static_cast<long long>(board_mw) &&
              (!power.low || !power.high || !(*power.low <= board_mw / 1000.0 && board_mw / 1000.0 <= *power.high &&
                                              *power.low <= *power.current && *power.current <= *power.high))))
        plan.unavailable.push_back({"Board power", "The board power target or its starting request cannot be written and restored."});
    else plan.board_mw = board_mw;
    plan.boost = boost.availability == Availability::available && boost.writable && boost.current &&
        *boost.current >= 0 && *boost.current <= 100;
    if (!plan.boost) plan.unavailable.push_back({"Voltage boost", "Voltage boost needs a readable starting request and a setter."});
    plan.curve = curve_planner_available && live.curve_writable && !live.curve.empty() && live.curve_model_max_rise_khz;
    if (!plan.curve) plan.reason = "Max it needs a complete writable V/F curve, clock grid and ramp planner.";
    plan.hold = live.hold_available;
    if (!plan.hold) plan.unavailable.push_back({"V/F point hold", "The interface to hold and release a V/F point is unavailable."});
    return plan;
}
TuningActions::TuningActions(TuningApi api, dc_gpu* gpu, const dc_gpu_identity& identity)
    : api_(std::move(api)), gpu_(gpu), identity_(identity), watch_(api_.markers, identity.uuid) {}
CurvePlan TuningActions::prepare_max(const PlannerApi& api, CurvePlanRequest request, bool step_measured) const {
    request.kind = CurvePlanKind::ramp;
    // The released action used the planner's fallback when NVML did not measure
    // the grid. Keep that ramp policy while retaining the inferred grid elsewhere.
    request.ramp_use_default_step = !step_measured;
    return plan_curve(api, request);
}
bool TuningActions::identity_ok() { dc_gpu_identity id{}; id.size = sizeof(id); return api_.identity && api_.identity(gpu_, &id) == DC_OK && same(identity_, id); }
bool TuningActions::record(dc_rails_hold_record& out) {
    out = {}; out.size = sizeof(out);
    if (!api_.headroom_record || api_.headroom_record(gpu_, &out) != DC_OK) return false;
    watch_.mirror(out.present ? std::optional<HeadroomRaise>(headroom_raise(out)) : std::nullopt);
    return true;
}
bool TuningActions::check_marker() {
    watch_.check([&](dc_rails_limit_set& limits) { return api_.limits && api_.limits(gpu_, &limits) == DC_OK; });
    const bool floor = adopt_steady_prior();
    return (watch_.status.state == HeadroomMarkerStatus::State::foreign && adopt_foreign_priors()) || floor;
}
// The same for the voltage floor of another window's steady clock.
bool TuningActions::adopt_steady_prior() {
    const auto plan = steady_ ? std::nullopt : steady_elsewhere();
    if (!plan || plan->floor_written_uv == plan->floor_prior_uv || !api_.lock || !api_.unlock || api_.lock(gpu_) != DC_OK) return false;
    Unlock unlock{api_, gpu_};
    return correct_initial(*plan);
}
bool TuningActions::adopt_foreign_priors() {
    const auto& raise = watch_.status.raise;
    if (!api_.initial_get || !api_.initial_set || !api_.lock || !api_.unlock || raise.rail < 0 || raise.rail >= DC_RAILS_COUNT ||
        api_.lock(gpu_) != DC_OK) return false;
    Unlock unlock{api_, gpu_};
    const auto rail = static_cast<int32_t>(raise.rail);
    int32_t has = 0, replaced = 0, values[DC_RAILS_LIMIT_FIELDS]{};
    if (api_.initial_get(gpu_, rail, &has, values) != DC_OK || !has) return false;
    HeadroomRaise adopted;
    for (uint32_t i = 0; i < DC_RAILS_LIMIT_FIELDS; ++i) {
        const auto prior = raise.without(rail, i, values[i]);
        if (prior == values[i]) continue;
        values[i] = static_cast<int32_t>(prior);
        adopted.written_uv[i] = prior;
    }
    if (adopted.fields().empty() || api_.initial_set(gpu_, rail, values, &replaced) != DC_OK) return false;
    watch_.status.adopted = adopted.fields();
    return true;
}
TuningResult TuningActions::keep_raised() {
    if (watch_.status.state != HeadroomMarkerStatus::State::raised) return {true, false, "headroom: no raised limits are waiting for an answer"};
    watch_.keep();
    return {true, false, "headroom: kept the raised limits as they are. 'Restart GPU device (PnP)' in the Device menu may clear "
                         "them later (tested on one card so far)."};
}
bool TuningActions::restore_headroom(std::string& why, std::string* restored) {
    if (!api_.headroom_record && !state_.headroom) return true;
    dc_rails_hold_record before{}; if (!record(before)) { why = "Headroom record unreadable"; return false; }
    if (!before.present) { state_.headroom = false; return true; }
    if (!state_.headroom || !api_.headroom_restore) { why = "Foreign or untracked headroom is present"; return false; }
    dc_rails_hold_outcome result{}; result.size = sizeof(result); dc_rails_setter_writes writes{}; writes.size = sizeof(writes);
    const auto status = api_.headroom_restore(gpu_, 0, &result, &writes);
    dc_rails_hold_record after{};
    if (status != DC_OK || result.ok != DC_RAILS_HOLD_OK || !record(after) || after.present) { why = result.message[0] ? result.message : "Headroom restoration unverified"; return false; }
    if (restored) *restored = result.message[0] ? result.message : "headroom restored";
    state_.headroom = false; return true;
}
TuningResult TuningActions::restore_raised() {
    TuningResult result{};
    if (!state_.headroom) { result.ok = true; result.message = "no raised limits to restore"; return result; }
    if (!gpu_ || !api_.lock || !api_.unlock || !api_.headroom_record || !api_.headroom_restore) { result.message = "Headroom restore interfaces unavailable"; return result; }
    if (api_.lock(gpu_) != DC_OK) { result.message = "GPU lock unavailable"; return result; } Unlock unlock{api_, gpu_};
    if (!identity_ok()) { result.message = "GPU identity unreadable or changed"; return result; }
    std::string restored;
    // A failed restore keeps the record, the flag and the hold; it is tried once more at once.
    if (!restore_headroom(result.message, &restored)) {
        result.may_have_changed = true; result.message.clear();
        if (!restore_headroom(result.message, &restored)) return result;
    }
    result.may_have_changed |= !restored.empty();
    result.ok = true; result.message = restored.empty() ? "no raised limits to restore" : restored; return result;
}
TuningResult TuningActions::hold(uint32_t domain, uint32_t voltage_uv, bool headroom, double margin_mv, bool xoc,
                                 bool allow_skipped_headroom) {
    TuningResult result{};
    if (!gpu_ || !api_.lock || !api_.unlock || !api_.vf_status || !api_.clock_status || !api_.vf_set || !api_.vf_clear || !api_.recovery_pending || !api_.recover || (headroom && !allow_skipped_headroom && !api_.headroom_record) || !voltage_uv || !std::isfinite(margin_mv) || margin_mv < 0) { result.message = "Hold interfaces or request unavailable"; return result; }
    if (api_.lock(gpu_) != DC_OK) { result.message = "GPU lock unavailable"; return result; } Unlock unlock{api_, gpu_};
    if (!identity_ok()) { result.message = "GPU identity unreadable or changed"; return result; }
    dc_rails_hold_record prior{}; dc_vf_lock_status vf{}; dc_clk_lock_status clk{};
    if (state_.owned || state_.headroom || state_.recovery || api_.recovery_pending(gpu_) || (api_.headroom_record && (!record(prior) || prior.present)) || api_.vf_status(gpu_, 0, 0, &vf) != DC_OK || vf.error[0] || vf.locked || api_.clock_status(gpu_, &clk) != DC_OK || clk.error[0] || clk.locked) { result.message = "Existing or unreadable lock, headroom, or recovery; no hold issued"; return result; }
    // Record the possible ownership before dispatch, including exceptions after SET.
    state_.max_point_cap_mv = 0; state_.yielded = state_.steady_kept = false;
    state_.owned = true; state_.confirmed = false; state_.domain = domain; state_.voltage_uv = voltage_uv; state_.tripped = false;
    dc_outcome out{}; result.may_have_changed = true;
    const auto status = api_.vf_set(gpu_, voltage_uv, 1, domain, &out);
    state_.recovery = api_.recovery_pending(gpu_) != 0;
    dc_vf_lock_status after{}; const bool read = identity_ok() && api_.vf_status(gpu_, 1, domain, &after) == DC_OK && !after.error[0];
    state_.confirmed = read && after.locked && after.lock.domain == domain && after.lock.lock_mode == 3 && after.lock.volt_uv == voltage_uv;
    if (!state_.confirmed || status != DC_OK || !out.ok || state_.recovery) { if (read && !after.locked && !state_.recovery) state_.owned = false; result.message = "Hold not confirmed; release or recovery may be required"; return result; }
    if (headroom) {
        // The core records the planned headroom before it writes; conservatively retain
        // ownership even if an exception prevents this caller reading the result.
        auto evidence = std::make_shared<HeadroomApplyEvidence>();
        evidence->target_uv = voltage_uv;
        evidence->margin_mv = margin_mv;
        state_.last_headroom_apply = evidence;
        const bool interfaces = api_.headroom_record && api_.headroom_apply && api_.headroom_restore && api_.headroom_live && api_.headroom_overwritten;
        if (const auto withheld = interfaces ? watch_.blocker() : std::string("Headroom interfaces unavailable"); !withheld.empty()) {
            evidence->outcome = HeadroomApplyOutcome::skipped_before_writer;
            evidence->detail = withheld;
            result.ok = allow_skipped_headroom;
            result.message = (allow_skipped_headroom ? "V/F hold confirmed. Optional headroom skipped: " : "Hold confirmed; ") + withheld;
            return result;
        }
        state_.headroom = true; dc_rails_hold_outcome raised{}; raised.size = sizeof(raised); dc_rails_setter_writes writes{}; writes.size = sizeof(writes);
        // A marker must be on disk before the limits move; without one the core refuses the raise.
        const auto before_write = [](void* watch, const dc_rails_hold_record* planned, char*, size_t) noexcept -> int32_t {
            try {
                if (static_cast<HeadroomWatch*>(watch)->before_raise(headroom_raise(*planned))) return DC_RAILS_HOLD_HOOK_PROCEED;
            } catch (...) {}
            return DC_RAILS_HOLD_HOOK_FALSE;
        };
        auto s = api_.headroom_apply(gpu_, voltage_uv / 1000.0, margin_mv, 0, 0, xoc ? 1 : 0, before_write, &watch_, &raised, &writes);
        const auto marker_problem = watch_.status.problem;
        if (s == DC_OK) {
            const auto* end = static_cast<const char*>(std::memchr(raised.message, 0, sizeof(raised.message)));
            if (end) evidence->detail.assign(raised.message, static_cast<size_t>(end - raised.message));
        }
        if (writes.attributes == 1 && writes.result.size == sizeof(writes.result)) {
            // The core exports bounded packet summaries, with no payloads or handles.
            for (unsigned i = 0; i < writes.result.observed_count && i < std::size(writes.result.observed); ++i) {
                const auto& entry = writes.result.observed[i];
                const auto* end = static_cast<const char*>(std::memchr(entry, 0, sizeof(entry)));
                if (end) evidence->last_writer_observations.emplace_back(entry, static_cast<size_t>(end - entry));
            }
        }
        dc_rails_hold_record r{}; if (!record(r)) { result.message = "Hold confirmed; headroom result unreadable"; return result; }
        state_.headroom = r.present != 0;
        if (s == DC_OK && !raised.key_error && !raised.aborted) {
            if (raised.ok == DC_RAILS_HOLD_OK && r.present == 1)
                evidence->outcome = HeadroomApplyOutcome::request_verified;
            else if (r.present == 0 && writes.calls == 0) {
                if (raised.ok == DC_RAILS_HOLD_OK) evidence->outcome = HeadroomApplyOutcome::already_sufficient;
                if (raised.ok == DC_RAILS_HOLD_NONE) evidence->outcome = HeadroomApplyOutcome::skipped_before_writer;
            }
        }
        if (s != DC_OK || raised.ok != DC_RAILS_HOLD_OK) {
            result.message=raised.message[0] ? raised.message : "Hold confirmed; headroom not confirmed";
            if (!marker_problem.empty()) result.message += ". " + marker_problem;
            const bool undispatched=s==DC_OK && raised.ok==DC_RAILS_HOLD_FAILED && !raised.aborted && !raised.key_error &&
                raised.reserved==DC_RAILS_HOLD_WRITER_ISSUED_NO_SET && r.present==0 &&
                writes.calls==1 && writes.attributes==1 && writes.last_attributes==1 &&
                writes.result.size==sizeof(writes.result) && writes.result.done==0 && writes.result.has_status==0;
            if (undispatched) evidence->outcome = HeadroomApplyOutcome::no_set_issued;
            if (allow_skipped_headroom && (undispatched || evidence->outcome == HeadroomApplyOutcome::skipped_before_writer)) {
                // The rail refusal is optional only if this exact primary hold
                // is still ours after the failed attempt and requires no recovery.
                state_.recovery=api_.recovery_pending(gpu_)!=0;
                dc_vf_lock_status current{};
                const bool verified=identity_ok() && api_.vf_status(gpu_,1,domain,&current)==DC_OK && !current.error[0];
                state_.confirmed=verified && current.locked && current.lock.domain==domain &&
                    current.lock.lock_mode==3 && current.lock.volt_uv==voltage_uv;
                if (verified && !state_.confirmed && !state_.recovery) state_.owned=false;
                if (state_.confirmed && !state_.recovery) {
                    result.ok=true;
                    result.message="V/F hold confirmed. Optional headroom skipped: "+result.message;
                }
            }
            return result;
        }
    }
    result.ok = true; result.message = "V/F hold confirmed"; return result;
}
TuningResult TuningActions::release() {
    // Final also when a part of it fails: what is left is an ordinary hold until it is released.
    state_.yielded = state_.steady_kept = false; state_.max_point_cap_mv = 0;
    return release_owned();
}
TuningResult TuningActions::yield() {
    bool lock_released = false;
    const auto result = release_owned(&lock_released);
    // A hold that something else had already ended does not come back. What is left of a steady clock is
    // taken off before it does.
    state_.yielded = (state_.yielded || (lock_released && state_.max_point_cap_mv > 0)) && !state_.owned && !state_.headroom && !state_.recovery;
    state_.steady_kept &= state_.owned || state_.yielded;
    return result;
}
// Each part is tried whatever became of the others: none may keep the clock up because another failed.
TuningResult TuningActions::release_owned(bool* lock_released) {
    if (!steady_) {
        auto result = release_lock();
        if (lock_released) *lock_released = result.may_have_changed;
        return result;
    }
    bool changed = false;
    const bool floor = drop_floor(changed);
    auto result = release_lock();
    if (lock_released) *lock_released = result.may_have_changed;
    const bool curve = drop_curve(changed);
    result.may_have_changed |= changed;
    if (floor && curve) {
        // The record names the hold too, so it stays until that is gone.
        const bool gone = !state_.owned && !state_.recovery;
        if (gone || !left_behind_) { state_.steady = false; state_.steady_mhz = 0; }
        if (gone) { steady_.reset(); left_behind_ = false; api_.steady->clear(identity_.uuid); }
    } else {
        result.message = std::string(result.ok ? "" : result.message + "; ") + "The " + (floor ? "flat V/F curve" : curve ? "core voltage floor" : "flat V/F curve and the core voltage floor") +
            " of the steady clock could not be taken off yet; Druta tries again";
        result.ok = false;
    }
    return result;
}
std::optional<int32_t> TuningActions::floor_request() {
    for (int i = 0; i < 2 && api_.limits; ++i) {
        dc_rails_limit_set set{}; set.size = sizeof(set);
        if (api_.limits(gpu_, &set) != DC_OK || !(set.present & 1u)) continue;
        const double uv = std::nearbyint(set.rails[0].fields[3] * 1000);
        if (std::isfinite(uv) && std::abs(uv) <= INT32_MAX) return static_cast<int32_t>(uv);
    }
    return {};
}
bool TuningActions::write_floor(int32_t request_uv) {
    dc_rails_raw_request request{}; request.size = sizeof(request); request.count = 1;
    request.order[0] = 3; request.passed[3] = 1; request.uv[3] = request_uv;
    dc_outcome out{}; dc_rails_setter_writes writes{}; writes.size = sizeof(writes);
    // The bound of the extended limits (XOC): the value is never above the held point, and that is within
    // the voltage limit the card has now, which may itself be above the normal bound.
    const auto status = api_.set_limits(gpu_, 0, &request, 1, 1, &out, &writes);
    return status == DC_OK && out.ok && floor_request() == request_uv;
}
// The requests of the steady points now, in their order. A point can be missing when the table has
// become another one since, for example with another driver: then nothing that was written is left there.
bool TuningActions::curve_requests(std::vector<std::optional<int64_t>>& now) {
    for (int i = 0; i < 2 && api_.snapshot; ++i) {
        auto curve = std::make_unique<dc_vf_delta_snapshot>(); curve->size = sizeof(*curve);
        if (api_.snapshot(gpu_, curve.get()) != DC_OK || !curve->count || curve->count > DC_VFP_POINTS) continue;
        now.clear();
        for (const auto& p : steady_->points) {
            const auto* end = curve->deltas + curve->count;
            const auto* row = std::find_if(static_cast<const dc_vf_delta*>(curve->deltas), end, [&](const dc_vf_delta& d) { return d.idx == p.idx; });
            now.push_back(row == end ? std::nullopt : std::optional<int64_t>(row->delta_khz));
        }
        return true;
    }
    return false;
}
// Only values that are still the written ones go back: a driver restart or another program may have replaced them.
bool TuningActions::drop_floor(bool& changed) {
    if (!floor_left_) return true;
    if (api_.lock(gpu_) != DC_OK) return false;
    Unlock unlock{api_, gpu_};
    if (!identity_ok()) return false;
    for (int i = 0; i < 2 && floor_left_; ++i) {
        const auto now = floor_request();
        if (!now) continue;
        if (*now != steady_->floor_written_uv) floor_left_ = false;
        else {
            // First, because the driver interface takes no lower voltage than the starting one or 650 mV.
            correct_initial(*steady_);
            changed = true; floor_left_ = !write_floor(steady_->floor_prior_uv);
        }
    }
    if (floor_left_) return false;
    correct_initial(*steady_);
    return true;
}
// A session that opened over the floor took it for the starting value.
bool TuningActions::correct_initial(const SteadyPlan& plan) {
    int32_t has = 0, replaced = 0, first[DC_RAILS_LIMIT_FIELDS]{};
    if (!api_.initial_get || !api_.initial_set || api_.initial_get(gpu_, 0, &has, first) != DC_OK || !has ||
        first[3] != plan.floor_written_uv || first[3] == plan.floor_prior_uv) return false;
    first[3] = plan.floor_prior_uv;
    return api_.initial_set(gpu_, 0, first, &replaced) == DC_OK;
}
bool TuningActions::drop_curve(bool& changed) {
    if (!curve_left_) return true;
    if (api_.lock(gpu_) != DC_OK) return false;
    Unlock unlock{api_, gpu_};
    if (!identity_ok()) return false;
    std::vector<std::optional<int64_t>> now;
    for (int i = 0; i < 2 && curve_requests(now); ++i) {
        std::vector<dc_vf_delta> back;
        for (size_t k = 0; k < now.size(); ++k)
            if (const auto& p = steady_->points[k]; now[k] == p.written_khz && p.prior_khz != p.written_khz) back.push_back({p.idx, p.prior_khz});
        if (back.empty()) { curve_left_ = false; return true; }
        dc_outcome out{}; changed = true;
        api_.apply_deltas(gpu_, back.data(), back.size(), &out);  // the next read decides
    }
    if (curve_requests(now))
        curve_left_ = !std::equal(now.begin(), now.end(), steady_->points.begin(), [](const auto& is, const SteadyPlan::Point& p) { return is != p.written_khz || p.prior_khz == p.written_khz; });
    return !curve_left_;
}
TuningResult TuningActions::flatten(const SteadyPlan& plan) {
    TuningResult result{};
    if (!gpu_ || !api_.lock || !api_.unlock || !api_.snapshot || !api_.apply_deltas || !api_.limits || !api_.set_limits || !api_.steady || !identity_.uuid[0]) {
        result.message = "Keeping the clock steady is unavailable for this card"; return result; }
    if (state_.maintenance_needed()) { result.message = "Release the V/F hold first"; return result; }
    if (api_.lock(gpu_) != DC_OK) { result.message = "GPU lock unavailable"; return result; } Unlock unlock{api_, gpu_};
    if (!identity_ok()) { result.message = "GPU identity unreadable or changed"; return result; }
    // On disk before anything is written, so that a crash in between leaves evidence.
    try { api_.steady->write(identity_.uuid, plan); }
    catch (const std::exception& error) { result.message = std::string("The clock is not kept steady: ") + error.what(); return result; }
    steady_ = plan; left_behind_ = floor_left_ = curve_left_ = false;
    // Another window may have taken its own steady clock off since the plan was made, and what was read then
    // was not the user's. Its record is gone by now, so what the card has is.
    std::vector<std::optional<int64_t>> prior;
    if (floor_request() != plan.floor_prior_uv || !curve_requests(prior) ||
        !std::equal(prior.begin(), prior.end(), plan.points.begin(), [](const auto& is, const SteadyPlan::Point& p) { return is == p.prior_khz; })) {
        steady_.reset(); api_.steady->clear(identity_.uuid);
        result.message = "The clock is not kept steady: the V/F curve or the lowest core voltage changed meanwhile"; return result;
    }
    state_.steady = true; state_.steady_mhz = plan.mhz;
    curve_left_ = !plan.points.empty();
    if (plan.points.empty()) { result.ok = true; result.message = "The curve is already flat"; return result; }
    std::vector<dc_vf_delta> rows;
    for (const auto& p : plan.points) rows.push_back({p.idx, p.written_khz});
    dc_outcome out{}; result.may_have_changed = true;
    const auto status = api_.apply_deltas(gpu_, rows.data(), rows.size(), &out);
    std::vector<std::optional<int64_t>> now;
    result.ok = status == DC_OK && out.ok && curve_requests(now) &&
        std::equal(now.begin(), now.end(), plan.points.begin(), [](const auto& is, const SteadyPlan::Point& p) { return is == p.written_khz; });
    result.message = result.ok ? "The top of the V/F curve is flat" : "The flat V/F curve could not be written";
    return result;
}
TuningResult TuningActions::raise_floor() {
    TuningResult result{};
    if (!state_.steady || !steady_) { result.message = "No steady clock"; return result; }
    if (steady_->floor_written_uv == steady_->floor_prior_uv) { result.ok = true; return result; }
    if (api_.lock(gpu_) != DC_OK) { result.message = "GPU lock unavailable"; return result; } Unlock unlock{api_, gpu_};
    if (!identity_ok()) { result.message = "GPU identity unreadable or changed"; return result; }
    floor_left_ = true; result.may_have_changed = true;
    result.ok = write_floor(steady_->floor_written_uv);
    result.message = result.ok ? "The core voltage floor is set" : "The core voltage floor could not be set";
    return result;
}
TuningResult TuningActions::recover_steady() {
    TuningResult result{}; result.ok = true;
    if (!gpu_ || !api_.steady || !identity_.uuid[0] || !api_.lock || !api_.unlock || !api_.apply_deltas || !api_.set_limits || state_.maintenance_needed()) return result;
    auto found = api_.steady->read(identity_.uuid);
    if (found.state != SteadyRecords::State::left_behind) return result;
    steady_ = std::move(found.plan);
    state_.steady = curve_left_ = floor_left_ = left_behind_ = true;
    state_.owned = true; state_.confirmed = false; state_.domain = 6; state_.voltage_uv = steady_->hold_uv;
    result = release();
    if (result.ok) result.message = result.may_have_changed
        ? "An earlier Druta session ended while it kept the clock steady. What it left on this card was taken off." : "";
    return result;
}
void TuningActions::without_steady(std::vector<dc_vf_point>& points, uint32_t freq_div, bool others) const {
    const auto plan = steady_ || !others ? steady_ : steady_elsewhere();
    if (!plan || (steady_ && !curve_left_) || !freq_div) return;
    for (auto& point : points)
        for (const auto& p : plan->points)
            if (p.idx == point.idx && p.written_khz == point.delta_khz) {
                // The requests do not give it exactly: the driver rounds the clock of a point with an offset.
                point.freq_mhz = p.prior_mhz > 0 ? p.prior_mhz : point.freq_mhz + (p.prior_khz - p.written_khz) / (1000.0 * freq_div);
                point.delta_khz = static_cast<decltype(point.delta_khz)>(p.prior_khz);
            }
}
std::optional<SteadyPlan> TuningActions::steady_elsewhere() const {
    if (!gpu_ || !api_.steady || !identity_.uuid[0]) return {};
    auto found = api_.steady->read(identity_.uuid);
    if (found.state != SteadyRecords::State::running) return {};
    return std::move(found.plan);
}
void TuningActions::without_steady(dc_vf_delta_snapshot& curve) const {
    const auto plan = steady_ ? steady_ : steady_elsewhere();
    if (!plan || (steady_ && !curve_left_)) return;
    for (uint32_t i = 0; i < curve.count; ++i)
        for (const auto& p : plan->points)
            if (p.idx == curve.deltas[i].idx && p.written_khz == curve.deltas[i].delta_khz) { curve.deltas[i].delta_khz = p.prior_khz; break; }
}
int32_t TuningActions::without_steady(uint32_t rail, uint32_t field, int32_t request_uv, bool others) const {
    if (rail != 0 || field != 3) return request_uv;
    const auto plan = steady_ || !others ? steady_ : steady_elsewhere();
    return plan && (!steady_ || floor_left_) && request_uv == plan->floor_written_uv ? plan->floor_prior_uv : request_uv;
}
TuningResult TuningActions::release_lock() {
    TuningResult result{}; if (!gpu_ || !api_.lock || !api_.unlock || !api_.vf_status || !api_.vf_clear || !api_.recovery_pending || !api_.recover) { result.message = "Release interfaces unavailable"; return result; }
    if (api_.lock(gpu_) != DC_OK) { result.message = "GPU lock unavailable"; return result; } Unlock unlock{api_, gpu_};
    if (!identity_ok()) { result.message = "GPU identity unreadable or changed"; return result; }
    if (!restore_headroom(result.message)) return result;
    if (api_.recovery_pending(gpu_)) { if (!state_.owned && !state_.recovery) { result.message = "Foreign V/F recovery left untouched"; return result; } state_.recovery = true; dc_outcome recovered{}; result.may_have_changed = true; if (api_.recover(gpu_, &recovered) != DC_OK || !recovered.ok || api_.recovery_pending(gpu_)) { result.message = "V/F recovery remains pending"; return result; } state_.recovery = false; }
    if (!state_.owned) { result.ok = true; result.message = "No owned hold"; return result; }
    dc_vf_lock_status vf{}; if (api_.vf_status(gpu_, 1, state_.domain, &vf) != DC_OK || vf.error[0]) { state_.confirmed = false; result.message = "Hold status unreadable; ownership retained"; return result; }
    if (!vf.locked || vf.lock.domain != state_.domain || vf.lock.lock_mode != 3 || vf.lock.volt_uv != state_.voltage_uv) { state_.owned = state_.confirmed = false; result.ok = true; result.message = "Owned hold no longer present; foreign request left untouched"; return result; }
    dc_outcome out{}; result.may_have_changed = true;
    if (api_.vf_clear(gpu_, 1, state_.domain, 1, state_.voltage_uv, &out) != DC_OK || !out.ok) { state_.confirmed = false; result.message = "Hold release failed; ownership retained"; return result; }
    dc_vf_lock_status after{}; if (!identity_ok() || api_.vf_status(gpu_, 1, state_.domain, &after) != DC_OK || after.error[0] || (after.locked && after.lock.volt_uv == state_.voltage_uv)) { state_.confirmed = false; result.message = "Hold release unverified; ownership retained"; return result; }
    state_.owned = state_.confirmed = false; result.ok = true; result.message = "Owned hold released"; return result;
}
TuningResult TuningActions::maintain() {
    if (left_behind_) return release();
    TuningResult result{}; result.ok = true;
    if (state_.owned || state_.headroom || state_.recovery) result = maintain_lock();
    // The flat curve and the floor belong to the hold and go with it, and so does their record.
    if (steady_ && !state_.owned && !state_.recovery) {
        const auto rest = release_owned();
        result.may_have_changed |= rest.may_have_changed;
        if (!rest.ok) { result.ok = false; result.message = rest.message; }
    }
    state_.steady_kept &= state_.owned || state_.yielded;
    return result;
}
TuningResult TuningActions::maintain_lock() {
    TuningResult result{}; if (!gpu_ || !api_.lock || !api_.unlock || !api_.vf_status || (state_.headroom && !api_.headroom_record)) { result.message = "Maintenance interfaces unavailable"; return result; }
    if (api_.lock(gpu_) != DC_OK) { result.message = "GPU lock unavailable"; return result; } Unlock unlock{api_, gpu_};
    if (!identity_ok()) { result.message = "GPU identity unreadable or changed"; return result; }
    dc_rails_hold_record r{}; if (api_.headroom_record && !record(r)) { result.message = "Headroom record unreadable"; return result; }
    if (!r.present) { state_.headroom = false; if (state_.owned) { dc_vf_lock_status vf{}; if (api_.vf_status(gpu_, 1, state_.domain, &vf) != DC_OK || vf.error[0]) { state_.confirmed = false; result.message = "Hold status transiently unreadable"; return result; } state_.confirmed = vf.locked && vf.lock.domain == state_.domain && vf.lock.lock_mode == 3 && vf.lock.volt_uv == state_.voltage_uv; if (!state_.confirmed && !state_.recovery) { state_.owned = false; result.ok = true; result.message = "The V/F hold is no longer in force. A driver reset or another tool ended it."; return result; } } result.ok = true; result.message = "No headroom maintenance required"; return result; }
    if (!state_.headroom) { result.message = "Foreign headroom left untouched"; return result; }
    dc_vf_lock_status vf{}; if (api_.vf_status(gpu_, 1, state_.domain, &vf) != DC_OK || vf.error[0]) { state_.confirmed = false; result.message = "Hold status transiently unreadable"; return result; }
    const bool own = state_.owned && vf.locked && vf.lock.domain == state_.domain && vf.lock.lock_mode == 3 && vf.lock.volt_uv == state_.voltage_uv;
    state_.confirmed = own;
    if (own && api_.headroom_live) { dc_outcome live{}; if (api_.headroom_live(gpu_, 0, nullptr, 0, 0, &live) != DC_OK) { result.message = "Live headroom check unreadable"; return result; } if (!live.ok) state_.tripped = true; }
    if (!own || state_.tripped) { result.may_have_changed = true; if (!restore_headroom(result.message)) return result; if (!own) state_.owned = false; result.ok = true; result.message = state_.tripped ? "Headroom removed after live limit trip" : "Headroom removed after hold changed"; return result; }
    if (api_.headroom_overwritten) { int32_t overwritten = 0; if (api_.headroom_overwritten(gpu_, 0, nullptr, &overwritten) != DC_OK || overwritten == 2) { result.message = "Headroom fields unreadable"; return result; } if (overwritten) { result.may_have_changed = true; if (!restore_headroom(result.message)) return result; result.message = "Headroom was changed externally and has been reconciled; explicit replan required"; result.ok = true; return result; } }
    result.ok = true; result.message = "Owned hold and headroom confirmed"; return result;
}
}
