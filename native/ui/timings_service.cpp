/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "timings_service.h"
#include <algorithm>
#include <cstring>
#include <iterator>
#include <regex>
#include <set>
namespace druta::ui {
namespace {
struct Guard {
    TimingsApi& api; dc_gpu* gpu; bool held;
    Guard(TimingsApi& a, dc_gpu* g) : api(a), gpu(g), held(a.lock && a.unlock && g && a.lock(g) == DC_OK) {}
    ~Guard() { if (held) api.unlock(gpu); }
};
bool same_id(const dc_gpu_identity& a, const dc_gpu_identity& b) {
    return a.slot[0] && b.slot[0] && (b.nvapi_ok || b.nvml_ok) && std::strcmp(a.slot, b.slot) == 0 &&
        std::strcmp(a.uuid, b.uuid) == 0 && a.nvapi_handle == b.nvapi_handle && a.nvapi_devid == b.nvapi_devid &&
        a.nvapi_subsys == b.nvapi_subsys && a.nvapi_selected == b.nvapi_selected && a.nvml_selected == b.nvml_selected &&
        a.nvml_has_devid == b.nvml_has_devid && a.nvml_devid == b.nvml_devid && a.nvml_subsys == b.nvml_subsys &&
        !a.pairing_error[0] && !b.pairing_error[0];
}
bool identity(TimingsApi& api, dc_gpu* gpu, const dc_gpu_identity& expected) {
    if (!api.identity) return false;
    for (int i = 0; i < 2; ++i) {
        dc_gpu_identity id{}; id.size = sizeof(id);
        if (api.identity(gpu, &id) == DC_OK && same_id(expected, id)) return true;
    }
    return false;
}
bool same_slot(const std::string& a, const std::string& b) {
    static const std::regex re("^([0-9A-Fa-f]{4}|[0-9A-Fa-f]{8}):([0-9A-Fa-f]{2}):([0-9A-Fa-f]{2})\\.([0-7])$");
    std::smatch x, y;
    if (!std::regex_match(a, x, re) || !std::regex_match(b, y, re)) return false;
    for (size_t i = 1; i < 5; ++i) if (std::stoul(x[i], nullptr, 16) != std::stoul(y[i], nullptr, 16)) return false;
    return true;
}
void state(TimingsApi& api, dc_gpu* gpu, std::optional<uint32_t>& memory, std::optional<uint32_t>& pstate, std::optional<int32_t>& offset) {
    if (!api.telemetry) return;
    // One failed read is no evidence of a changed clock.
    for (int i = 0; i < 2; ++i) {
        dc_telemetry t{}; t.size = sizeof(t);
        if (api.telemetry(gpu, &t) != DC_OK) continue;
        if (t.present & DC_T_MEM) memory = t.mem;
        if (t.present & DC_T_PSTATE) pstate = t.pstate;
        if (t.present & DC_T_MEM_OFF) offset = t.mem_off;
        if (memory && pstate) return;
    }
}
// Reported clocks may wander by a rounding step while the PLL holds still.
bool same_clock(const std::optional<uint32_t>& a, const std::optional<uint32_t>& b) {
    return a && b && *a && *b && (*a > *b ? *a - *b : *b - *a) <= 5;
}
bool same_layout(const TimingSnapshot& a, const TimingSnapshot& b) {
    return a.codename == b.codename && same_slot(a.slot, b.slot);
}
// A write and its readback belong to one steady clock state.
bool same_band(const TimingSnapshot& a, const TimingSnapshot& b) {
    return a.ok && b.ok && a.top_band && b.top_band && same_layout(a, b) && same_clock(a.memory_after_mhz, b.memory_before_mhz) &&
        a.pstate_after == b.pstate_before && (!a.offset_after || !b.offset_before || a.offset_after == b.offset_before);
}
uint32_t field_of(uint32_t word, uint32_t mask) {
    if (!mask) return 0;
    while (!(mask & 1)) { mask >>= 1; word >>= 1; }
    return word & mask;
}
const TimingWord* word_of(const TimingSnapshot& s, const std::string& reg) {
    const auto w = std::find_if(s.broadcast.begin(), s.broadcast.end(), [&](const auto& x) { return x.name == reg; });
    return w == s.broadcast.end() ? nullptr : &*w;
}
bool same_geometry(const TimingPlan& a, const TimingPlan& b) {
    return a.ok && b.ok && a.field == b.field && a.reg == b.reg && a.offset == b.offset && a.mask == b.mask;
}
// Why this snapshot cannot be written, or nothing.
std::string blocked(const TimingSnapshot& s) {
    if (!s.ok) return s.message.empty() ? "The timings could not be read" : s.message;
    if (!s.writable) return "Memory timings can be changed on GeForce GTX 10 and older cards; this one only shows them";
    if (!s.top_band) return s.pstate_before && *s.pstate_before != 0 ? "The card is not at P0" :
        !s.pstate_before || !s.pstate_after ? "The performance state could not be read" : "The memory clock is not steady at P0";
    return {};
}
TimingPlan make_plan(const TimingSnapshot& s, const TimingRequest& request) {
    TimingPlan p; p.slot = s.slot; p.codename = s.codename; p.field = request.field; p.value = request.value;
    const auto* field = timing_field(s, request.field);
    const auto* word = field ? word_of(s, field->reg) : nullptr;
    if (!field || !word || field->structural) { p.message = "not a timing of this card"; return p; }
    if (request.value > field->maximum) { p.message = "must be 0 to " + std::to_string(field->maximum); return p; }
    p.reg = field->reg; p.offset = word->offset; p.mask = field->maximum << field->lo; p.prior_word = word->value;
    p.prior = (word->value & p.mask) >> field->lo;
    p.target_word = (word->value & ~p.mask) | (request.value << field->lo);
    p.no_change = p.target_word == p.prior_word; p.ok = true;
    return p;
}
TimingBatchPlan make_batch(const TimingSnapshot& source, const std::vector<TimingRequest>& requests) {
    TimingBatchPlan batch; batch.slot = source.slot; batch.codename = source.codename; batch.baseline = source;
    batch.message = blocked(source);
    if (!batch.message.empty()) return batch;
    if (requests.empty()) { batch.message = "No timing is selected"; return batch; }
    std::set<std::string> seen;
    auto working = source;
    batch.no_change = true;
    // Fields of one register follow each other; each plan starts from the word the one before leaves.
    for (const auto& request : requests) {
        if (!seen.insert(request.field).second) { batch.message = request.field + " is listed twice"; return batch; }
        auto plan = make_plan(working, request);
        if (!plan.ok) { batch.message = request.field + ": " + plan.message; return batch; }
        batch.no_change = batch.no_change && plan.no_change;
        for (auto& word : working.broadcast) if (word.name == plan.reg) word.value = plan.target_word;
        batch.fields.push_back(std::move(plan));
    }
    batch.ok = true;
    batch.message = batch.no_change ? "The card already uses these timings" : "Timings checked";
    return batch;
}
std::vector<TimingRequest> requests(const TimingBatchPlan& plan) {
    std::vector<TimingRequest> result;
    for (const auto& f : plan.fields) result.push_back({f.field, f.value});
    return result;
}
std::string names(const std::vector<std::string>& list) {
    std::string out;
    for (const auto& name : list) out += (out.empty() ? "" : ", ") + name;
    return out;
}
}
const TimingField* timing_field(const TimingSnapshot& s, const std::string& name) {
    const auto f = std::find_if(s.fields.begin(), s.fields.end(), [&](const auto& x) { return x.name == name; });
    return f == s.fields.end() ? nullptr : &*f;
}
std::optional<uint32_t> timing_value(const TimingSnapshot& s, const std::string& name) {
    const auto* field = timing_field(s, name);
    const auto* word = field ? word_of(s, field->reg) : nullptr;
    if (!word) return {};
    return (word->value >> field->lo) & field->maximum;
}
TimingsService::TimingsService(TimingsApi a, dc_gpu* gpu, const dc_gpu_identity& id, TimingDevice& device, TimingStockStore stock)
    : api_(a), gpu_(gpu), target_(id), device_(device), stock_(std::move(stock)) {}
TimingSnapshot TimingsService::capture() {
    Guard guard(api_, gpu_);
    if (!guard.held) { TimingSnapshot s; s.message = "The card is busy"; return s; }
    return capture_locked();
}
TimingSnapshot TimingsService::capture_locked() {
    TimingSnapshot s;
    if (!identity(api_, gpu_, target_)) { s.message = "The card could not be identified"; return s; }
    s.slot = target_.slot;
    state(api_, gpu_, s.memory_before_mhz, s.pstate_before, s.offset_before);
    const auto read = device_.read();
    state(api_, gpu_, s.memory_after_mhz, s.pstate_after, s.offset_after);
    s.codename = read.chip.codename; s.family = read.chip.family; s.writable = read.chip.writable;
    if (!read.ok) { s.message = read.error; return s; }
    if (!identity(api_, gpu_, target_)) { s.message = "The card changed during the read"; return s; }
    const auto& layout = timing_layout(read.chip.layout);
    for (const auto& reg : layout.registers) {
        const auto word = std::find_if(read.words.begin(), read.words.end(), [&](const auto& w) { return w.first == reg.name; });
        if (word != read.words.end()) s.broadcast.push_back({reg.name, layout.base + reg.offset, word->second});
    }
    for (const auto& f : layout.fields) if (word_of(s, f.reg))
        s.fields.push_back({f.name, f.reg, f.description, f.lo, f.lo + f.width - 1u, (1u << f.width) - 1u, f.structural});
    if (s.codename.empty()) s.codename = s.family; // a chip of a known generation without its own name here
    s.memory_clock_stable = same_clock(s.memory_before_mhz, s.memory_after_mhz) &&
        (!s.offset_before || !s.offset_after || s.offset_before == s.offset_after);
    if (s.memory_clock_stable && s.pstate_before && s.pstate_before == s.pstate_after) {
        s.top_band = *s.pstate_before == 0;
        dc_capabilities caps{}; caps.size = sizeof(caps);
        // Compute loads run in P2. It counts only at the highest memory clock the card lists.
        if (*s.pstate_before == 2 && s.offset_before && api_.capabilities && api_.capabilities(gpu_, &caps) == DC_OK &&
            caps.mem_clock_count && caps.mem_clock_count <= std::size(caps.mem_clocks)) {
            const auto top = *std::max_element(caps.mem_clocks, caps.mem_clocks + caps.mem_clock_count);
            s.top_band = top > 0 && *s.memory_before_mhz - *s.offset_before / 2.0 >= top - 5.0;
        }
    }
    s.ok = true;
    // A register that did not answer the first time joins the stock values when it does.
    if (s.top_band && (!initial_ || (s.codename == initial_->codename && s.broadcast.size() > initial_->broadcast.size()))) keep_initial(s);
    return s;
}
void TimingsService::keep_initial(const TimingSnapshot& first) {
    if (!initial_ && !(stock_.load && stock_.load(kept_) && kept_.codename == first.codename)) kept_ = {first.codename, {}};
    initial_ = first;
    const auto before = kept_.words.size();
    for (auto& word : initial_->broadcast) {
        const auto known = std::find_if(kept_.words.begin(), kept_.words.end(), [&](const auto& w) { return w.first == word.name; });
        if (known != kept_.words.end()) word.value = known->second;
        else kept_.words.emplace_back(word.name, word.value);
    }
    if (kept_.words.size() != before && stock_.save) stock_.save(kept_);
}
TimingBatchPlan TimingsService::preview(const std::vector<TimingRequest>& selected) {
    return make_batch(capture(), selected);
}
TimingBatchResult TimingsService::apply(const TimingBatchPlan& plan, const std::function<void(const TimingBatchPlan&)>& before_write) {
    TimingBatchResult result;
    if (!plan.ok) { result.message = plan.message.empty() ? "The timings were not checked" : plan.message; return result; }
    std::vector<std::string> sent, waiting; // registers
    TimingBatchPlan undo = plan;
    undo.no_change = false; undo.fields.clear();
    const auto finish = [&](std::string message) {
        if (result.may_have_changed) message += "; written before that: " + names(sent) + ". Undo puts back what was written";
        else message += "; nothing was written";
        result.message = std::move(message);
        return result;
    };
    try {
        Guard guard(api_, gpu_);
        if (!guard.held) return finish("The card is busy");
        auto current = capture_locked();
        const auto fresh = make_batch(current, requests(plan));
        if (!fresh.ok) return finish(fresh.message);
        if (!same_layout(plan.baseline, current)) return finish("The card changed since the timings were checked");
        if (!same_band(plan.baseline, current)) return finish("The memory clock changed since the timings were checked");
        for (size_t i = 0; i < plan.fields.size(); ++i)
            if (!same_geometry(plan.fields[i], fresh.fields[i]) || plan.fields[i].prior != fresh.fields[i].prior)
                return finish(plan.fields[i].field + " changed on the card since the timings were checked");
        if (fresh.no_change) { result.ok = true; result.message = fresh.message; return result; }
        for (const auto& field : fresh.fields)
            if (std::find(waiting.begin(), waiting.end(), field.reg) == waiting.end()) waiting.push_back(field.reg);
        for (const auto& reg : waiting) {
            const auto* start = word_of(current, reg);
            uint32_t target = start->value;
            std::vector<TimingPlan> changes;
            for (const auto& field : fresh.fields) if (field.reg == reg) {
                target = (target & ~field.mask) | (field.target_word & field.mask);
                if (field.no_change) continue;
                auto saved = field; saved.value = field.prior; // back to what it was
                changes.push_back(std::move(saved));
            }
            if (changes.empty()) continue;
            const auto known = undo.fields;
            undo.fields.insert(undo.fields.end(), changes.begin(), changes.end());
            if (before_write) before_write(undo);
            // The backup before the first write takes time, in which the card can leave P0: check again after it.
            const auto guarded = capture_locked();
            const auto* now = word_of(guarded, reg);
            if (!same_band(current, guarded) || !now || now->value != start->value) {
                undo.fields = known;
                return finish(guarded.ok && guarded.top_band ? reg + " changed on the card" : guarded.ok ? blocked(guarded) : guarded.message);
            }
            std::string error; bool issued = false;
            const bool written = device_.write(reg, target, error, issued);
            if (issued) { result.may_have_changed = true; result.undo = undo; sent.push_back(reg); }
            else undo.fields = known;
            if (!written) return finish(reg + " was not written: " + error);
            const auto after = capture_locked();
            const auto* back = word_of(after, reg);
            if (!same_band(guarded, after) || !back)
                return finish(reg + " could not be checked after the write: " + (after.ok ? "the memory clock state changed" : after.message));
            if (back->value != target) {
                std::vector<std::string> refused;
                for (const auto& field : fresh.fields) if (field.reg == reg && ((back->value ^ target) & field.mask)) refused.push_back(field.field);
                return finish(back->value == start->value ? "The card ignored the write to " + reg
                    : "The card kept other values than requested in " + (refused.empty() ? reg : names(refused)));
            }
            current = after;
        }
        const auto final = make_batch(current, requests(plan));
        if (!final.ok || !final.no_change) return finish("The timings changed again after the write");
        result.ok = true; result.message = "Timings applied and read back";
        return result;
    } catch (const std::exception& error) { return finish(error.what()); }
}
TimingBatchResult TimingsService::restore(const TimingBatchPlan& undo, const std::function<void(const TimingBatchPlan&)>& before_write) {
    TimingBatchResult result;
    const auto fresh = preview(requests(undo));
    if (!fresh.ok) { result.message = fresh.message; return result; }
    if (undo.codename != fresh.codename || !same_slot(undo.slot, fresh.slot)) { result.message = "These timings belong to a different card"; return result; }
    for (size_t i = 0; i < fresh.fields.size(); ++i) {
        const auto& now = fresh.fields[i]; const auto& old = undo.fields[i];
        if (!same_geometry(now, old)) { result.message = "These timings belong to a different register layout"; return result; }
        if (now.prior != old.value && now.prior != field_of(old.target_word, old.mask) &&
            std::find(old.written.begin(), old.written.end(), now.prior) == old.written.end()) {
            result.message = old.field + " was changed by something else since; nothing was written";
            return result;
        }
    }
    return apply(fresh, before_write);
}
TimingBatchPlan TimingsService::preview_initial() {
    TimingBatchPlan plan;
    if (!initial_) { plan.message = "The stock timings are not known yet: the card has not been at P0 since Druta opened it"; return plan; }
    std::vector<TimingRequest> values;
    for (const auto& field : initial_->fields) if (!field.structural) values.push_back({field.name, *timing_value(*initial_, field.name)});
    const auto now = capture();
    if (now.ok && !same_layout(*initial_, now)) { plan.message = "The stock timings belong to a different card"; return plan; }
    return make_batch(now, values);
}
TimingBatchResult TimingsService::restore_initial(const std::function<void(const TimingBatchPlan&)>& before_write) {
    return apply(preview_initial(), before_write);
}
void merge_timing_undo(std::optional<TimingBatchPlan>& record, const TimingBatchPlan& next) {
    if (!record) { record = next; return; }
    auto fields = std::move(record->fields);
    *record = next;
    for (const auto& field : next.fields) {
        const auto old = std::find_if(fields.begin(), fields.end(), [&](const auto& x) { return x.field == field.field; });
        if (old == fields.end()) { fields.push_back(field); continue; }
        if (!same_geometry(*old, field)) { *old = field; continue; }
        old->written.push_back(field_of(old->target_word, old->mask));
        old->target_word = field.target_word;
    }
    record->fields = std::move(fields);
}
void note_timing_writes(TimingBatchPlan& record, const TimingBatchPlan& issued) {
    for (auto& field : record.fields) for (const auto& write : issued.fields) if (same_geometry(field, write))
        field.written.push_back(field_of(write.target_word, write.mask));
}
}
