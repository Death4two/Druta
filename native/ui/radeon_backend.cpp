/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "radeon_backend.h"
#include "inpout.h"
#include "profile_catalog.h"
#include "radeon_profile.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace druta::ui {
namespace {
template<size_t N> void copy_text(char (&out)[N], const std::string& value) { std::snprintf(out, N, "%s", value.c_str()); }

// The fields that the Radeon page shows. Others, such as Adrenalin's automatic tuning, are read but never written.
bool offered(int field) {
    return field == od8::core_max || field == od8::core_min || field == od8::memory_max || field == od8::power_percent ||
        field == od8::memory_timing || field == od8::zero_rpm || field == od8::zero_rpm_stop || field == od8::core_voltage ||
        field == od8::tdc_percent || od8::is_fan_curve(field);
}
std::string limit_text(const SmuLimits& limits) {
    const auto side = [](const std::optional<uint32_t>& v) { return v ? std::to_string(*v) + " MHz" : std::string("automatic"); };
    return "minimum " + side(limits.low) + ", maximum " + side(limits.high);
}

// Nothing when the regulator takes this offset.
std::string rail_offset_error(Rail rail, int millivolts) {
    const auto range = rail_offset_range(rail);
    if (millivolts >= range.low && millivolts <= range.high && millivolts % regulator_offset_step == 0) return {};
    return std::string(rail_name(rail)) + ": the offset has to be " + std::to_string(range.low) + " to " + std::to_string(range.high) + " mV in steps of " + std::to_string(regulator_offset_step);
}

class RadeonBackend final : public IBackend {
public:
    explicit RadeonBackend(RadeonHost host) : host_(std::move(host)), adl_(host_.adl) {}
    std::vector<Device> enumerate() override {
        std::vector<RadeonAdapter> cards;
        std::string error;
        std::vector<Device> out;
        if (!adl_.adapters(cards, error)) return out;
        for (const auto& card : cards) out.push_back({card.slot, card.name, card.uuid});
        return out;
    }
    bool open(const std::string& slot, std::string& error) override {
        close();
        std::vector<RadeonAdapter> cards;
        if (!adl_.adapters(cards, error)) return false;
        const auto found = std::find_if(cards.begin(), cards.end(), [&](const auto& c) { return c.slot == slot; });
        if (found == cards.end()) { error = "AMD's driver does not list a card at " + slot; return false; }
        card_ = *found;
        data_.family = card_->family;
        data_.clocks_offered = card_->family == family_rdna3;
        driver_ = adl_.driver_version();
        bios_ = adl_.bios_version(card_->index);
        return true;
    }
    // Requests stay on the card, as Adrenalin's do; closing writes nothing.
    void close() override {
        card_.reset(); regulators_.reset(); metrics_.reset(); smu_.reset(); port_.reset(); unread_ = false; undo_.clear(); data_ = {}; registers_ = {};
        driver_.clear(); bios_.clear();
    }
    LiveData read(bool details) override {
        LiveData live;
        if (!card_) { live.status = "No Radeon card is open"; return live; }
        identify(live.identity);
        std::string error;
        RadeonSensors sensors;
        const auto query = [&] { live.telemetry_valid = adl_.sensors(card_->index, sensors, error); };
        // SOCCLK and FCLK as the firmware has them, where the driver does not report them.
        if (metrics_) {
            const auto clocks = metrics_->read(query, [&] {
                const auto one = [&](int sensor) { const auto at = sensors.find(sensor); return at == sensors.end() ? std::nullopt : std::optional<int>(at->second); };
                return std::array<std::optional<int>, 3>{one(pmlog::temp_edge), one(pmlog::temp_hotspot), one(pmlog::temp_memory)};
            });
            if (live.telemetry_valid && clocks.soc) sensors.emplace(pmlog::soc_clock, clocks.soc);
            if (live.telemetry_valid && clocks.fabric) sensors.emplace(pmlog::fabric_clock, clocks.fabric);
        } else query();
        live.connected = live.telemetry_valid;
        if (live.telemetry_valid) { telemetry(sensors, live.telemetry); data_.sensors = std::move(sensors); }
        else live.telemetry_error = error;
        if (details || data_.stale || data_.settings.empty()) {
            if (read_settings()) live.connected = true;
            if (smu_) read_ranges();
            if (regulators_ && unread_) read_regulators();
        }
        live.status = live.connected ? "Connected" : error;
        publish(live);
        return live;
    }
    ActionResult execute(const Command& command) override {
        ActionResult result;
        if (!card_) { result.message = "No Radeon card is open"; return result; }
        const RadeonRequest none;
        const auto& request = command.radeon ? *command.radeon : none;
        switch (command.operation) {
        case Command::Operation::radeon_apply: return apply(request.changes);
        case Command::Operation::radeon_clock_start: return start_clocks();
        case Command::Operation::radeon_clock_stop: return stop_clocks();
        case Command::Operation::radeon_clock_limits: return limit_clock(request.clock, request.limits);
        case Command::Operation::radeon_regulator: return regulate(request);
        case Command::Operation::reset_controls: return reset();
        case Command::Operation::save_profile:
        case Command::Operation::save_full_profile: return save(command);
        case Command::Operation::load_profile:
        case Command::Operation::apply_catalog_profile:
        case Command::Operation::preflight_catalog_profile: return load(command);
        case Command::Operation::undo: return undo();
        default: result.message = "This action is for NVIDIA cards"; return result;
        }
    }
private:
    struct RailWrite { Rail rail = Rail::core; bool gain = false; uint16_t value = 0; };
    struct UndoPoint { std::string label; std::vector<RadeonChange> changes; std::optional<SmuClock> clock; SmuLimits limits; std::vector<RailWrite> rails;
        std::vector<UndoPoint> parts; }; // of a profile, in the order they were written
    RadeonHost host_;
    RadeonAdl adl_;
    std::optional<RadeonAdapter> card_;
    std::shared_ptr<RegisterPort> port_;
    bool unread_ = false;
    std::unique_ptr<RadeonSmu> smu_;
    std::unique_ptr<SmuMetrics> metrics_;
    std::unique_ptr<RadeonRegulators> regulators_;
    RegulatorRegisters registers_{};
    std::string driver_, bios_;
    RadeonData data_;
    std::vector<UndoPoint> undo_;

    void identify(dc_gpu_identity& id) const {
        id.size = sizeof(id);
        copy_text(id.slot, card_->slot); copy_text(id.requested_slot, card_->slot);
        copy_text(id.name, card_->name); copy_text(id.uuid, card_->uuid);
        copy_text(id.driver, driver_); copy_text(id.vbios, bios_);
        id.admin = host_.administrator && host_.administrator();
    }
    static void telemetry(const RadeonSensors& sensors, dc_telemetry& out) {
        out.size = sizeof(out);
        const auto get = [&](int sensor, uint64_t bit, auto& target) {
            const auto found = sensors.find(sensor);
            if (found == sensors.end()) return;
            target = static_cast<std::remove_reference_t<decltype(target)>>(found->second);
            out.present |= bit;
        };
        get(pmlog::core_clock, DC_T_CORE, out.core);
        get(pmlog::memory_clock, DC_T_MEM, out.mem);
        get(pmlog::temp_edge, DC_T_TEMP_EDGE, out.temp_edge);
        get(pmlog::temp_hotspot, DC_T_TEMP_HOTSPOT, out.temp_hotspot);
        get(pmlog::board_power, DC_T_POWER_W, out.power_w);
        get(pmlog::core_voltage, DC_T_VCORE_MV, out.vcore_mv);
        get(pmlog::core_activity, DC_T_UTIL_GPU, out.util_gpu);
        get(pmlog::memory_activity, DC_T_UTIL_FB, out.util_fb);
        if ((out.present & DC_T_TEMP_EDGE) && (out.present & DC_T_TEMP_HOTSPOT)) {
            out.temp_delta = out.temp_hotspot - out.temp_edge; out.present |= DC_T_TEMP_DELTA;
        }
        const auto percent = sensors.find(pmlog::fan_percent), rpm = sensors.find(pmlog::fan_rpm);
        if (percent != sensors.end() || rpm != sensors.end()) {
            out.fan_count = out.num_fans = 1; out.present |= DC_T_NUM_FANS;
            auto& fan = out.fans[0];
            if (percent != sensors.end()) { fan.has_duty = 1; fan.duty = static_cast<decltype(fan.duty)>(percent->second); }
            if (rpm != sensors.end()) { fan.has_rpm = 1; fan.rpm = static_cast<decltype(fan.rpm)>(rpm->second); }
        }
    }
    bool read_settings() {
        bool unsupported = false;
        std::string error;
        RadeonSettings settings;
        if (adl_.settings(card_->index, settings, unsupported, error)) {
            data_.settings = std::move(settings); data_.stale = false; data_.note.clear();
            // Overdrive 8 is older than RDNA 3, and the meaning of its fields changed between the generations.
            data_.tuning = card_->family == family_rdna3;
            if (!data_.tuning) data_.note = card_->family ? "Druta tunes RDNA 3 graphics cards (RX 7000). It only shows the values of this one."
                : "The driver did not say which generation this card is, so Druta only shows its values.";
            return true;
        }
        if (unsupported) { data_.settings.clear(); data_.tuning = data_.stale = false; }
        else data_.stale = true; // the controls stay: a write reads the card again first
        data_.note = error;
        return false;
    }
    void read_ranges() {
        for (auto& clock : data_.clocks) {
            SmuRange range;
            std::string error;
            if (smu_->range(clock.clock, range, error)) { clock.range = range; data_.clocks_note.clear(); }
            else data_.clocks_note = error; // the earlier range stays; a write reads it again
        }
    }
    void publish(LiveData& live) const {
        auto shown = std::make_shared<RadeonData>(data_);
        shown->clocks_ready = smu_ != nullptr;
        if (smu_) shown->firmware = smu_->version();
        shown->regulators_ready = regulators_ != nullptr;
        for (size_t i = 0; i < radeon_rails.size(); ++i) {
            auto& rail = shown->rails[i];
            if (registers_[i].offset) rail.offset = regulator_offset(*registers_[i].offset);
            rail.gain = registers_[i].gain; rail.original_gain = registers_[i].original_gain; rail.stored_gain = registers_[i].stored_gain;
        }
        live.radeon = std::move(shown);
        live.reset_controls_available = data_.tuning || smu_;
        live.undo_available = !undo_.empty();
        if (!undo_.empty()) live.undo_label = undo_.back().label;
    }
    RadeonClock& clock_state(SmuClock clock) { return data_.clocks[clock == SmuClock::fabric ? 1 : 0]; }

    ActionResult write(const std::vector<RadeonChange>& changes, bool record) {
        ActionResult result;
        if (!data_.tuning) { result.message = data_.note.empty() ? "The settings of this card have not been read yet" : data_.note; return result; }
        for (const auto& change : changes) if (!offered(change.field)) { result.message = "Druta does not write this setting"; return result; }
        // The state to go back to is a fresh one: Adrenalin may have changed the card since the last poll.
        bool unsupported = false;
        RadeonSettings before, after;
        if (!adl_.settings(card_->index, before, unsupported, result.message)) return result;
        const auto written = adl_.apply(card_->index, changes, after);
        result.ok = written.ok; result.may_have_changed = written.sent; result.message = written.error;
        if (!after.empty()) { data_.settings = after; data_.stale = false; }
        if (!written.sent) return result;
        UndoPoint point;
        std::string names;
        for (const auto& change : changes) {
            const std::string name = radeon_field_name(change.field);
            if (names.find(name) == std::string::npos) names += (names.empty() ? "" : ", ") + name;
        }
        for (const auto& [field, row] : before) {
            const bool asked = std::any_of(changes.begin(), changes.end(), [&](const auto& c) { return c.field == field; });
            const auto now = after.find(field);
            if (!offered(field) || (!asked && (now == after.end() || now->second.current == row.current))) continue;
            point.changes.push_back({field, row.current == row.stock ? std::nullopt : std::optional<int>(row.current)});
        }
        point.label = names;
        if (record && !point.changes.empty()) remember(std::move(point));
        if (result.ok) {
            if (changes.size() == 1) {
                const int value = after[changes[0].field].current;
                result.readback = value; result.requested = changes[0].value.value_or(value);
                result.message = names + ": " + std::to_string(value) + " confirmed by the driver";
            } else result.message = names + ": set and confirmed by the driver";
        }
        return result;
    }
    void remember(UndoPoint point) {
        undo_.push_back(std::move(point));
        if (undo_.size() > 32) undo_.erase(undo_.begin());
    }
    ActionResult apply(const std::vector<RadeonChange>& changes) { return write(changes, true); }

    // Opens the registers, and then whatever answers: the clocks and the voltage regulators do not need each other.
    ActionResult start_clocks() {
        ActionResult result;
        if (!data_.clocks_offered) { result.message = "Druta knows the SOCCLK, FCLK and voltage regulator requests of RDNA 3 graphics cards only"; return result; }
        std::string error;
        if (!smu_) {
            port_ = host_.registers ? host_.registers(*card_, error) : nullptr;
            if (!port_) { result.message = error; data_.clocks_note = error; return result; }
            auto smu = std::make_unique<RadeonSmu>(port_, host_.wait);
            if (!smu->probe(error)) { port_.reset(); result.message = error; data_.clocks_note = error; return result; }
            smu_ = std::move(smu);
            metrics_ = std::make_unique<SmuMetrics>(port_);
        }
        if (!data_.clocks[0].range || !data_.clocks[1].range) read_ranges();
        if (!regulators_) start_regulators();
        const bool clocks = data_.clocks[0].range || data_.clocks[1].range;
        result.ok = clocks || regulators_;
        result.message = clocks ? "SOCCLK and FCLK limits are ready (SMU " + smu_->version() + ")" : data_.clocks_note;
        result.message += regulators_ ? ". Voltage regulators: " + data_.regulator_chips : ". " + data_.regulators_note;
        return result;
    }
    // Lets go of the registers, which removes the driver. Nothing on the card changes, and Undo still knows the earlier values.
    ActionResult stop_clocks() {
        ActionResult result;
        regulators_.reset(); metrics_.reset(); smu_.reset(); port_.reset();
        registers_ = {}; unread_ = false;
        data_.regulator_chips.clear(); data_.regulators_note.clear(); data_.clocks_note.clear();
        result.ok = true;
        result.message = "Direct access is off. What is set on the card stays";
        return result;
    }
    void start_regulators() {
        auto regulators = std::make_unique<RadeonRegulators>(create_regulator_bus(port_, [this, adapter = card_->index](uint8_t chip, const std::vector<uint8_t>& bytes, std::string& error) {
            return adl_.regulator_i2c_write(adapter, chip, bytes, error); }, host_.wait));
        if (!regulators->probe(data_.regulators_note)) return;
        regulators_ = std::move(regulators);
        data_.regulator_chips = regulators_->chips();
        const auto note = data_.regulators_note; // of a chip that is missing
        read_regulators();
        if (data_.regulators_note.empty()) data_.regulators_note = note;
    }
    // A register that cannot be read now keeps its last value.
    RegulatorRegisters read_regulators() {
        std::string error;
        const auto now = regulators_->read(error);
        unread_ = !error.empty();
        for (size_t i = 0; i < now.size(); ++i) {
            if (now[i].offset) registers_[i].offset = now[i].offset;
            if (now[i].gain) registers_[i].gain = now[i].gain;
            if (now[i].original_gain) registers_[i].original_gain = now[i].original_gain;
            if (now[i].stored_gain) registers_[i].stored_gain = now[i].stored_gain;
        }
        data_.regulators_note = error;
        return now;
    }
    ActionResult regulate(const RadeonRequest& request) {
        ActionResult result;
        if (!regulators_) { result.message = "Turn on direct access first"; return result; }
        std::vector<RailWrite> writes;
        std::string names;
        const auto name = [&](const std::string& text) { names += (names.empty() ? "" : ", ") + text; };
        for (const auto& [rail, millivolts] : request.offsets) {
            const auto& now = registers_[static_cast<size_t>(rail)].offset;
            if (!now) { result.message = std::string(rail_name(rail)) + " has no offset on this card"; return result; }
            if (const auto wrong = rail_offset_error(rail, millivolts); !wrong.empty()) { result.message = wrong; return result; }
            writes.push_back({rail, false, regulator_offset(*now, millivolts)});
            name(std::string(rail_name(rail)) + " offset " + (millivolts > 0 ? "+" : "") + std::to_string(millivolts) + " mV");
        }
        if (request.current_scale) {
            const int percent = *request.current_scale;
            if (percent < regulator_scale_low || percent > regulator_scale_high) { result.message = "The current scale has to be 100 to 400 %"; return result; }
            bool any = false;
            for (const Rail rail : radeon_rails) {
                const auto& row = registers_[static_cast<size_t>(rail)];
                if (!row.gain || !row.original_gain) continue;
                writes.push_back({rail, true, regulator_gain(*row.original_gain, percent)}); any = true;
            }
            if (!any) { result.message = "The original current gains of this card are not known"; return result; }
            name("current scale " + std::to_string(percent) + " %");
        }
        if (writes.empty()) { result.message = "There is nothing to change"; return result; }
        return write_rails(writes, names, true);
    }
    // All of them, or after a failure none: what was written before it goes back.
    ActionResult write_rails(const std::vector<RailWrite>& writes, const std::string& names, bool record) {
        ActionResult result;
        if (!regulators_) { result.message = "Turn on direct access first"; return result; }
        std::vector<RailWrite> before;
        const auto send = [&](const RailWrite& write) { return write.gain ? regulators_->set_gain(write.rail, write.value) : regulators_->set_offset(write.rail, write.value); };
        const auto known = [&](const RailWrite& write) -> std::optional<uint16_t>& { auto& row = registers_[static_cast<size_t>(write.rail)]; return write.gain ? row.gain : row.offset; };
        // The state to go back to is a fresh one.
        const auto fresh = read_regulators();
        for (const auto& write : writes) {
            const auto& read = fresh[static_cast<size_t>(write.rail)];
            if (!(write.gain ? read.gain : read.offset)) { result.message = data_.regulators_note; return result; }
        }
        for (const auto& write : writes) {
            auto& now = known(write);
            if (*now == write.value) continue;
            const RailWrite old{write.rail, write.gain, *now};
            const auto reply = send(write);
            result.may_have_changed = result.may_have_changed || reply.sent;
            if (reply.sent) before.push_back(old);
            if (reply.ok) { now = write.value; continue; }
            result.message = std::string(rail_name(write.rail)) + ": " + reply.error;
            bool back = true;
            for (auto at = before.rbegin(); at != before.rend(); ++at) {
                const bool restored = send(*at).ok;
                back = back && restored;
                if (restored) known(*at) = at->value;
            }
            read_regulators();
            if (!before.empty()) result.message += back ? ". The earlier values are set again" : ". The earlier values could not all be set again: cut the PC's power to clear the regulators";
            return result;
        }
        result.ok = true;
        result.message = names + (before.empty() ? ": the card has that already" : ": confirmed by the voltage regulator");
        if (record && !before.empty()) { UndoPoint point; point.label = names; point.rails = std::move(before); remember(std::move(point)); }
        return result;
    }
    ActionResult reset_regulators() {
        ActionResult result;
        std::vector<RailWrite> writes;
        for (const Rail rail : radeon_rails) {
            const auto& now = registers_[static_cast<size_t>(rail)];
            if (now.offset) writes.push_back({rail, false, regulator_offset(*now.offset, 0)});
            if (now.gain && now.original_gain) writes.push_back({rail, true, *now.original_gain});
        }
        return write_rails(writes, "Voltage regulators without offsets and at 100 %", true);
    }
    ActionResult limit_clock(SmuClock clock, const SmuLimits& limits, bool record = true) {
        ActionResult result;
        if (clock != SmuClock::soc && clock != SmuClock::fabric) { result.message = "Druta sets SOCCLK and FCLK here only"; return result; }
        if (!smu_) { result.message = "Turn on direct access first"; return result; }
        const std::string name = smu_clock_name(clock);
        auto& state = clock_state(clock);
        const auto before = state.requested;
        const auto reply = smu_->set(clock, limits);
        state.took = reply.ok ? std::optional<SmuRange>(reply.took) : std::nullopt;
        result.ok = reply.ok; result.may_have_changed = reply.sent; result.message = reply.error;
        if (!reply.ok) {
            if (!reply.sent) return result;
            // One of the two limits may be in force without the other: go back to the last known request.
            const auto back = smu_->set(clock, before.value_or(SmuLimits{}));
            if (back.ok) { state.requested = before.value_or(SmuLimits{}); state.took = back.took; result.message += ". The earlier limits are set again (" + limit_text(*state.requested) + ")"; }
            else { state.requested.reset(); result.message += ". The limits are now unknown: set them to automatic, or restart the PC"; }
            return result;
        }
        state.requested = limits;
        if (record) {
            UndoPoint point;
            point.clock = clock; point.limits = before.value_or(SmuLimits{});
            point.label = name + " limits" + (before ? "" : " (back to automatic)");
            remember(std::move(point));
        }
        result.message = name + ": " + limit_text(limits) + ". The card took " + std::to_string(reply.took.low) + " to " + std::to_string(reply.took.high) + " MHz";
        if (state.range && ((limits.high && *limits.high > state.range->high && reply.took.high <= state.range->high) ||
            (limits.low && *limits.low > state.range->high && reply.took.low <= state.range->high)))
            result.message += ": its power controller does not go above " + std::to_string(state.range->high) + " MHz";
        return result;
    }
    ActionResult reset() {
        ActionResult result;
        std::vector<RadeonChange> changes;
        for (const auto& row : data_.settings) if (offered(row.first)) changes.push_back({row.first, {}});
        const auto step = [&](const char* name, ActionResult part) {
            result.steps.push_back({name, part.ok, part.message});
            result.may_have_changed = result.may_have_changed || part.may_have_changed;
        };
        if (data_.tuning && !changes.empty()) step("Driver settings", write(changes, true));
        if (smu_) {
            step("SOCCLK", limit_clock(SmuClock::soc, {}));
            step("FCLK", limit_clock(SmuClock::fabric, {}));
        }
        if (regulators_) step("Voltage regulators", reset_regulators());
        result.ok = !result.steps.empty();
        for (const auto& part : result.steps) {
            result.ok = result.ok && part.ok;
            if (!part.ok) result.message += (result.message.empty() ? "" : "; ") + part.name + ": " + part.message;
        }
        if (result.steps.empty()) result.message = "There is nothing to reset on this card";
        else if (result.ok) result.message = smu_ ? std::string("The card has AMD's defaults again, SOCCLK and FCLK are automatic") + (regulators_ ? ", and the voltage regulators have no offset and report the full current" : "")
            : std::string("The card has AMD's defaults again") + (data_.clocks_offered ? ". SOCCLK, FCLK and the voltage regulators were not touched: direct access is not turned on" : "");
        return result;
    }
    // Takes back the newest part first. What could not be taken back stays in point.
    ActionResult take_back(UndoPoint& point) {
        if (point.parts.empty()) return point.clock ? limit_clock(*point.clock, point.limits, false) :
            !point.rails.empty() ? write_rails({point.rails.rbegin(), point.rails.rend()}, point.label, false) : write(point.changes, false);
        ActionResult result;
        bool changed = false;
        while (!point.parts.empty()) {
            result = take_back(point.parts.back());
            changed = result.may_have_changed = result.may_have_changed || changed;
            if (!result.ok) return result;
            point.parts.pop_back();
        }
        return result;
    }
    ActionResult undo() {
        ActionResult result;
        if (undo_.empty()) { result.message = "There is nothing to undo"; return result; }
        result = take_back(undo_.back());
        if (result.ok) { result.message = "Undone: " + undo_.back().label; undo_.pop_back(); }
        return result;
    }

    // ---- Profiles ----
    bool fresh_settings(RadeonSettings& out, std::string& error) {
        for (int tries = 3; tries; --tries) {
            bool unsupported = false;
            if (adl_.settings(card_->index, out, unsupported, error)) return true;
            if (unsupported) return false;
        }
        return false;
    }
    // What the card has now. Values that Druta does not know are left out, or named when they could not be read.
    ActionResult save(const Command& command) {
        ActionResult result;
        RadeonProfile profile;
        profile.uuid = card_->uuid; profile.slot = card_->slot;
        if (!data_.tuning) read_settings();
        if (data_.tuning) {
            RadeonSettings now;
            if (!fresh_settings(now, result.message)) return result;
            for (const auto& [field, row] : now) if (offered(field)) profile.settings[field] = row.current == row.stock ? std::nullopt : std::optional<int>(row.current);
        }
        if (smu_) for (size_t i = 0; i < data_.clocks.size(); ++i) profile.clocks[i] = data_.clocks[i].requested;
        if (regulators_) {
            auto now = read_regulators();
            if (unread_) now = read_regulators();
            for (const Rail rail : radeon_rails) {
                const auto at = static_cast<size_t>(rail);
                if (now[at].offset) {
                    const int offset = regulator_offset(*now[at].offset);
                    if (rail_offset_error(rail, offset).empty()) { profile.offsets[rail] = offset; continue; }
                } else if (!registers_[at].offset) continue; // the card does not have it
                profile.incomplete.push_back(std::string(rail_name(rail)) + " offset");
            }
            for (const auto& row : now) if (row.gain && row.original_gain) { profile.current_scale = regulator_scale(*row.original_gain, *row.gain); break; }
            const bool usable = profile.current_scale && *profile.current_scale >= regulator_scale_low && *profile.current_scale <= regulator_scale_high;
            if (!usable) {
                profile.current_scale.reset();
                if (std::any_of(registers_.begin(), registers_.end(), [](const auto& row) { return row.gain && row.original_gain; })) profile.incomplete.push_back("Power and current limit");
            }
        }
        if (profile.settings.empty() && !profile.sets_clocks() && !profile.sets_regulators()) { result.message = data_.note.empty() ? "There is nothing to save on this card" : data_.note; return result; }
        try {
            auto document = radeon_profile_document(profile);
            if (command.return_captured_profile) result.captured_profile = std::make_shared<const ProfileJson>(std::move(document));
            else write_profile(command.profile_path, document);
        } catch (const std::exception& e) { result.message = e.what(); return result; }
        result.ok = true;
        result.message = "The settings of this card are saved";
        if (const auto note = radeon_profile_note(profile); !note.empty()) result.message += ". " + note;
        return result;
    }
    // Checks everything before the first write. After a failure the card gets back what it had.
    ActionResult load(const Command& command) {
        ActionResult result;
        RadeonProfile profile;
        try {
            if (command.operation == Command::Operation::load_profile) profile = parse_radeon_profile(read_profile(command.profile_path));
            else if (command.catalog_profile) profile = parse_radeon_profile(*command.catalog_profile);
            else throw std::runtime_error("No profile was given");
        } catch (const std::exception& e) { result.message = e.what(); return result; }
        if (profile.uuid != card_->uuid) { result.message = "This profile belongs to another card"; return result; }
        // At sign-in nobody can turn on direct access. It is on for this load only, and the user's own switch decides what comes after.
        const bool opened = !smu_ && command.unattended && (profile.sets_clocks() || profile.sets_regulators());
        if (opened) for (int tries = 3; tries && !(smu_ && (regulators_ || !profile.sets_regulators())); --tries) start_clocks();
        result = load(profile, command.operation == Command::Operation::preflight_catalog_profile);
        if (opened && smu_) stop_clocks();
        return result;
    }
    ActionResult load(const RadeonProfile& profile, bool check_only) {
        ActionResult result;
        std::string absent;
        const auto leave_out = [&](const std::string& name) { if (absent.find(name) == std::string::npos) absent += (absent.empty() ? "" : ", ") + name; };
        std::vector<RadeonChange> changes;
        if (!profile.settings.empty()) {
            RadeonSettings now;
            if (!fresh_settings(now, result.message)) return result;
            if (!data_.tuning) read_settings();
            if (!data_.tuning) { result.message = data_.note; return result; }
            for (const auto& [field, value] : profile.settings) {
                const auto row = now.find(field);
                const std::string name = radeon_field_name(field);
                if (row == now.end()) { if (value) leave_out(name); continue; }
                if (value && (*value < row->second.low || *value > row->second.high)) {
                    result.message = name + ": the profile has " + std::to_string(*value) + ", this card takes " + std::to_string(row->second.low) + " to " + std::to_string(row->second.high) + ". Nothing was changed";
                    return result;
                }
                if (value.value_or(row->second.stock) != row->second.current) changes.push_back({field, value});
            }
        }
        const char* closed = "This profile sets SOCCLK, FCLK or the voltage regulator: turn on Direct access first. Nothing was changed";
        if (profile.sets_clocks() && !smu_) { result.message = data_.clocks_note.empty() ? closed : data_.clocks_note; return result; }
        // Voltages go up before the clocks change, and down after it.
        std::vector<RailWrite> before, after;
        if (profile.sets_regulators()) {
            if (!regulators_) { result.message = !data_.regulators_note.empty() ? data_.regulators_note : !data_.clocks_note.empty() ? data_.clocks_note : closed; return result; }
            auto fresh = read_regulators();
            if (unread_) fresh = read_regulators();
            // A register that failed now, or that may only have failed, is no missing one.
            const auto unreadable = [&](bool known) { result.message = data_.regulators_note + ". Nothing was changed"; return known || unread_; };
            for (const auto& [rail, millivolts] : profile.offsets) {
                if (const auto wrong = rail_offset_error(rail, millivolts); !wrong.empty()) { result.message = wrong + ". Nothing was changed"; return result; }
                const auto& now = fresh[static_cast<size_t>(rail)].offset;
                if (!now) {
                    if (!millivolts && !registers_[static_cast<size_t>(rail)].offset) continue;
                    if (unreadable(registers_[static_cast<size_t>(rail)].offset.has_value())) return result;
                    leave_out(std::string(rail_name(rail)) + " offset"); continue;
                }
                if (regulator_offset(*now) == millivolts) continue;
                (millivolts > regulator_offset(*now) ? before : after).push_back({rail, false, regulator_offset(*now, millivolts)});
            }
            if (const auto scale = profile.current_scale) {
                if (*scale < regulator_scale_low || *scale > regulator_scale_high) { result.message = "The current scale has to be 100 to 400 %. Nothing was changed"; return result; }
                bool any = false;
                for (const Rail rail : radeon_rails) {
                    const auto& row = fresh[static_cast<size_t>(rail)];
                    const auto& known = registers_[static_cast<size_t>(rail)];
                    if (!row.gain || !row.original_gain) {
                        if (known.gain && known.original_gain && unreadable(true)) return result;
                        continue;
                    }
                    any = true;
                    if (regulator_scale(*row.original_gain, *row.gain) != *scale) after.push_back({rail, true, regulator_gain(*row.original_gain, *scale)});
                }
                if (!any && *scale != regulator_scale_low) {
                    if (unreadable(false)) return result;
                    leave_out("Power and current limit");
                }
                result.message.clear();
            }
        }
        const auto left = absent.empty() ? std::string{} : ". This card does not have these now, so they were left out: " + absent;
        if (check_only) { result.ok = true; result.message = "This profile fits this card" + left; return result; }

        auto earlier = std::move(undo_);
        undo_.clear();
        const auto step = [&](ActionResult part) {
            result.may_have_changed = result.may_have_changed || part.may_have_changed;
            if (!part.ok) result.message = part.message;
            return part.ok;
        };
        result.ok = (before.empty() || step(write_rails(before, "Voltage offsets", true))) && (changes.empty() || step(write(changes, true)));
        for (size_t i = 0; i < profile.clocks.size() && result.ok; ++i)
            if (profile.clocks[i]) result.ok = step(limit_clock(data_.clocks[i].clock, *profile.clocks[i]));
        result.ok = result.ok && (after.empty() || step(write_rails(after, "Voltage regulators", true)));
        UndoPoint point;
        point.label = "profile"; point.parts = std::move(undo_);
        undo_ = std::move(earlier);
        if (result.ok) {
            result.message = (point.parts.empty() ? "The card has these settings already" : "The profile is set and confirmed by the card") + left;
            if (!point.parts.empty()) remember(std::move(point));
            return result;
        }
        if (point.parts.empty()) return result;
        if (const auto back = take_back(point); back.ok) result.message += ". The settings from before the profile are set again";
        else { result.message += ". Not everything could be set back (" + back.message + "). Undo tries the rest again"; remember(std::move(point)); }
        return result;
    }
};

class GpuRouter final : public IBackend {
public:
    GpuRouter(std::unique_ptr<IBackend> nvidia, std::unique_ptr<IBackend> radeon)
        : nvidia_(std::move(nvidia)), radeon_(std::move(radeon)), active_(nvidia_.get()) {}
    PlannerApi planner_api() const override { return nvidia_->planner_api(); }
    void configure_i2c_discovery(std::function<bool()> cancelled, std::function<void(const I2cDiscoveryProgress&)> progress, const std::wstring& path) override {
        nvidia_->configure_i2c_discovery(std::move(cancelled), std::move(progress), path);
    }
    void configure_clock_check_cancellation(std::function<bool()> cancelled) override { nvidia_->configure_clock_check_cancellation(std::move(cancelled)); }
    std::vector<Device> enumerate() override {
        // One maker's driver failing must not hide the cards of the other.
        auto out = list(*nvidia_);
        radeons_ = list(*radeon_);
        out.insert(out.end(), radeons_.begin(), radeons_.end());
        return out;
    }
    bool open(const std::string& slot, std::string& error) override {
        const auto listed = [&] { return std::any_of(radeons_.begin(), radeons_.end(), [&](const auto& d) { return d.slot == slot; }); };
        if (!listed()) radeons_ = list(*radeon_);
        active_ = listed() ? radeon_.get() : nvidia_.get();
        return active_->open(slot, error);
    }
    void close() override { active_->close(); }
    bool auxiliary_cleanup_needed() const override { return active_->auxiliary_cleanup_needed(); }
    ActionResult prepare_close() override { return active_->prepare_close(); }
    std::optional<I2cViewData> i2c_state() const override { return active_->i2c_state(); }
    bool maintenance_needed() const override { return active_->maintenance_needed(); }
    std::optional<TuningState> tuning_state() const override { return active_->tuning_state(); }
    std::optional<FrequencyLockData> frequency_state() const override { return active_->frequency_state(); }
    ActionResult maintain() override { return active_->maintain(); }
    void set_live_readouts(bool shown) override { active_->set_live_readouts(shown); }
    void set_rail_readouts(bool shown) override { active_->set_rail_readouts(shown); }
    void set_policy_readouts(bool open) override { active_->set_policy_readouts(open); }
    LiveData read(bool details) override { return active_->read(details); }
    LiveData rediscover_capabilities() override { return active_->rediscover_capabilities(); }
    ActionResult execute(const Command& command) override { return active_->execute(command); }
private:
    std::unique_ptr<IBackend> nvidia_, radeon_;
    IBackend* active_;
    std::vector<Device> radeons_;
    static std::vector<Device> list(IBackend& backend) { try { return backend.enumerate(); } catch (...) { return {}; } }
};
bool is_administrator() {
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID group = nullptr;
    BOOL member = FALSE;
    if (!AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &group)) return false;
    if (!CheckTokenMembership(nullptr, group, &member)) member = FALSE;
    FreeSid(group);
    return member != FALSE;
}
}
std::optional<int> RadeonData::current_scale() const {
    for (const auto& rail : rails) if (rail.gain && rail.original_gain) return regulator_scale(*rail.original_gain, *rail.gain);
    return std::nullopt;
}
std::optional<int> RadeonData::stored_scale() const {
    for (const auto& rail : rails) if (rail.stored_gain && rail.original_gain) return regulator_scale(*rail.original_gain, *rail.stored_gain);
    return std::nullopt;
}
RadeonHost system_radeon_host() {
    RadeonHost host;
    host.adl = system_adl();
    host.wait = smu_pause;
    host.administrator = is_administrator;
    host.registers = [](const RadeonAdapter& card, std::string& error) -> std::unique_ptr<RegisterPort> {
        RegisterBlock block, memory;
        if (!is_administrator()) { error = "Direct access needs administrator rights. Restart Druta as administrator"; return {}; }
        if (!radeon_register_block(card.instance, card.bus, card.device, card.function, block, memory, error)) return {};
        return open_inpout(block, memory, error);
    };
    return host;
}
std::unique_ptr<IBackend> create_radeon_backend(RadeonHost host) { return std::make_unique<RadeonBackend>(std::move(host)); }
std::unique_ptr<IBackend> create_gpu_backend(std::unique_ptr<IBackend> nvidia, std::unique_ptr<IBackend> radeon) {
    return std::make_unique<GpuRouter>(std::move(nvidia), std::move(radeon));
}
}
