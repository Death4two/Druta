/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "timing_driver.h"
#include <drutacore/drutacore.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>
namespace druta::ui {
struct TimingsApi {
    decltype(&dc_gpu_identity_get) identity = nullptr;
    decltype(&dc_gpu_read_telemetry) telemetry = nullptr;
    decltype(&dc_gpu_capabilities_get) capabilities = nullptr;
    decltype(&dc_gpu_lock) lock = nullptr;
    decltype(&dc_gpu_unlock) unlock = nullptr;
};
struct TimingWord { std::string name; uint32_t offset = 0, value = 0; }; // offset in BAR0
struct TimingField {
    std::string name, reg, description;
    uint32_t lo = 0, hi = 0, maximum = 0;
    bool structural = false; // read, never written by a request
};
struct TimingSnapshot {
    bool ok = false, memory_clock_stable = false;
    // The card was at P0 (or at its highest memory clock in P2) with a steady
    // memory clock before and after the read. Writes need this.
    bool top_band = false;
    bool writable = false; // this chip generation takes timing writes
    std::string slot, codename, family, message;
    std::optional<uint32_t> memory_before_mhz, memory_after_mhz, pstate_before, pstate_after;
    std::optional<int32_t> offset_before, offset_after; // raw driver units
    std::vector<TimingWord> broadcast;
    std::vector<TimingField> fields;
};
const TimingField* timing_field(const TimingSnapshot& snapshot, const std::string& name);
std::optional<uint32_t> timing_value(const TimingSnapshot& snapshot, const std::string& name);
struct TimingRequest {
    std::string field; uint32_t value = 0;
    bool operator==(const TimingRequest& other) const { return field == other.field && value == other.value; }
};
struct TimingPlan {
    bool ok = false, no_change = false;
    std::string message, slot, codename, field, reg;
    uint32_t value = 0, prior = 0, offset = 0, mask = 0, prior_word = 0, target_word = 0;
    // Undo records only: further values this session wrote to the field after
    // the recorded original. Undo accepts them as its own.
    std::vector<uint32_t> written;
};
struct TimingBatchPlan {
    bool ok = false, no_change = false;
    std::string message, slot, codename;
    TimingSnapshot baseline;
    std::vector<TimingPlan> fields;
};
struct TimingBatchResult {
    bool ok = false, may_have_changed = false;
    std::string message;
    std::optional<TimingBatchPlan> undo; // only fields whose register write was sent
};
// Adds a later edit's Undo to a record: each field keeps the earliest original,
// and what the session wrote since stays known as its own.
void merge_timing_undo(std::optional<TimingBatchPlan>& record, const TimingBatchPlan& next);
// Tells a record what another edit, given by its own Undo, wrote to its fields.
void note_timing_writes(TimingBatchPlan& record, const TimingBatchPlan& issued);
class TimingsService {
public:
    TimingsService(TimingsApi api, dc_gpu* gpu, const dc_gpu_identity& target, TimingDevice& device, TimingStockStore stock = {});
    TimingSnapshot capture();
    TimingBatchPlan preview(const std::vector<TimingRequest>& requests);
    // Writes each register once, with all of its requested fields, and reads it
    // back. before_write gets the Undo of everything sent so far plus the
    // register that follows.
    TimingBatchResult apply(const TimingBatchPlan& plan, const std::function<void(const TimingBatchPlan&)>& before_write = {});
    TimingBatchResult restore(const TimingBatchPlan& undo, const std::function<void(const TimingBatchPlan&)>& before_write = {});
    // The stock values: the first ones read at P0 since the PC started.
    TimingBatchPlan preview_initial();
    TimingBatchResult restore_initial(const std::function<void(const TimingBatchPlan&)>& before_write = {});
    const std::optional<TimingSnapshot>& initial_snapshot() const { return initial_; }
private:
    TimingsApi api_; dc_gpu* gpu_; dc_gpu_identity target_{}; TimingDevice& device_; TimingStockStore stock_; TimingStock kept_;
    std::optional<TimingSnapshot> initial_;
    TimingSnapshot capture_locked();
    void keep_initial(const TimingSnapshot& first);
};
}
