// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tune_resume.h"

#include <cmath>
#include <filesystem>
#include <stdexcept>

#include "profile_catalog.h"
#include "session.h"

namespace druta::ui {
namespace {
constexpr const char* kFormat = "druta-tune-resume";

const ControlState& control(const SessionSnapshot& s, ControlId id) { return s.data.controls[static_cast<std::size_t>(id)]; }
const AdvancedControl* advanced(const SessionSnapshot& s, AdvancedKind kind, std::optional<std::uint32_t> domain = {}) {
    for (const auto& one : s.data.advanced_controls)
        if (one.id.kind == kind && (!domain || one.id.domain == *domain)) return &one;
    return nullptr;
}
bool present(const ProfileJson& tune, const char* key) { return tune.contains(key) && !tune[key].is_null(); }
bool zero(const ProfileJson& value) {
    if (value.is_number()) return value.get<double>() == 0;
    for (const auto& one : value)
        if (!zero(one)) return false;
    return true;
}
void drop_zero(ProfileJson& tune, const char* key) {
    if (!present(tune, key)) return;
    ProfileJson& value = tune[key];
    if (value.is_object())
        for (auto one = value.begin(); one != value.end();) one = zero(*one) ? value.erase(one) : std::next(one);
    if (zero(value)) tune.erase(key);
}
void drop(ProfileJson& tune, std::initializer_list<const char*> keys) {
    for (const char* key : keys) tune.erase(key);
}
constexpr std::initializer_list<const char*> kPower = {"power_limit_mw", "power_target_pcm", "current_limits_ma", "current_limits_note",
                                                        "power_policies", "power_policy_pins", "power_policy_names"};
constexpr std::initializer_list<const char*> kCore = {"core_off_mhz", "vf_deltas"};
constexpr std::initializer_list<const char*> kMemory = {"mem_off_units", "mem_off_true_mhz", "mem_off_scale"};
bool stock_power(const ProfileJson& tune, const SessionSnapshot& s) {
    const auto& power = control(s, ControlId::power);
    if (present(tune, "power_policy_pins") && !tune["power_policy_pins"].empty()) return false;
    if (!power.stock) return true;  // nothing says that it was changed
    if (present(tune, "power_limit_mw")) return std::abs(tune["power_limit_mw"].get<double>() / 1000 - *power.stock) < 0.5;
    const auto* percent = advanced(s, AdvancedKind::power_target);
    return !present(tune, "power_target_pcm") || !percent || !percent->state.stock ||
           std::abs(tune["power_target_pcm"].get<double>() / 1000 - *percent->state.stock) < 0.05;
}
// A profile that asks for nothing is not one.
void settle(TuneResume& tune) {
    if (!tune.document.is_null() && !inspect_profile(tune.document).valid) tune.document = nullptr;
}
}  // namespace

TuneResume tune_for_restart(ProfileJson tune, const SessionSnapshot& before, TuneKeep keep) {
    TuneResume out{before.data.identity.uuid, before.selected_slot, {}, {}};
    // The controller keeps its voltage, the BIOS values belong to the restart, and a label is saved anyway.
    drop(tune, {"i2c", "bios_clocks", "power_policy_names"});
    tune["incomplete"] = ProfileJson::array();
    drop_zero(tune, "vf_deltas");
    drop_zero(tune, "core_off_mhz");
    if (present(tune, "mem_off_units") && zero(tune["mem_off_units"])) drop(tune, kMemory);
    for (const char* key : {"clock_domain_offsets_mhz", "volt_boost_pct", "nvvdd_offset_mv", "msvdd_offsets_mv"}) drop_zero(tune, key);
    if (!present(tune, "rail_limits_uv") || zero(tune["rail_limits_uv"])) drop(tune, {"rail_limits_uv", "rail_limits_mv"});
    if (present(tune, "fan_manual") && tune["fan_manual"] == false) drop(tune, {"fan_manual", "fan_pct", "fan_control_state"});
    const bool limit = present(tune, "power_limit_mw");
    if (stock_power(tune, before)) drop(tune, kPower);
    else if (!keep.power) { // the request alone; the policies follow the changed limits
        const ProfileJson board = limit ? tune["power_limit_mw"] : ProfileJson();
        drop(tune, kPower);
        if (limit) tune["power_limit_mw"] = board;
    }
    if (!keep.voltage) drop(tune, {"volt_boost_pct", "nvvdd_offset_mv", "msvdd_offsets_mv", "rail_limits_uv", "rail_limits_mv"});
    out.document = std::move(tune);
    settle(out);
    if (const auto* ratio = advanced(before, AdvancedKind::xbar_ratio);
        ratio && ratio->state.current && ratio->state.stock && *ratio->state.current != *ratio->state.stock)
        out.xbar_ratio = ratio->state.current;
    return out;
}

std::vector<std::string> fit_tune(TuneResume& tune, const SessionSnapshot& now) {
    std::vector<std::string> left_out;
    const auto outside = [](const ControlState& state, double value) {
        return !state.low || !state.high || value < *state.low - 1e-6 || value > *state.high + 1e-6;
    };
    if (auto& document = tune.document; !document.is_null()) {
        if (present(document, "core_off_mhz") && outside(control(now, ControlId::core), document["core_off_mhz"].get<double>())) {
            drop(document, kCore);
            left_out.push_back("core offset");
        }
        if (present(document, "mem_off_true_mhz") && outside(control(now, ControlId::memory), document["mem_off_true_mhz"].get<double>())) {
            drop(document, kMemory);
            left_out.push_back("memory offset");
        }
        if (present(document, "power_limit_mw") && outside(control(now, ControlId::power), document["power_limit_mw"].get<double>() / 1000)) {
            drop(document, kPower);
            left_out.push_back("power limit");
        }
        if (present(document, "clock_domain_offsets_mhz")) {
            auto& offsets = document["clock_domain_offsets_mhz"];
            for (auto one = offsets.begin(); one != offsets.end();) {
                const auto* row = advanced(now, AdvancedKind::clock_domain, static_cast<std::uint32_t>(std::stoul(one.key())));
                // Some clocks have to be tested in every session before they take an offset.
                if (row && row->tested_pattern && !outside(row->state, one->get<double>())) { ++one; continue; }
                left_out.push_back(row ? row->label + " offset" : "clock offset " + one.key());
                one = offsets.erase(one);
            }
            if (offsets.empty()) document.erase("clock_domain_offsets_mhz");
        }
        settle(tune);
    }
    if (tune.xbar_ratio && !advanced(now, AdvancedKind::xbar_ratio)) {
        tune.xbar_ratio.reset();
        left_out.push_back("XBAR/SYS ratio");
    }
    return left_out;
}

void write_tune_resume(const std::wstring& path, const TuneResume& tune) {
    write_profile(path, {{"format", kFormat}, {"version", 1}, {"uuid", tune.uuid}, {"slot", tune.slot}, {"document", tune.document},
        {"xbar_ratio", tune.xbar_ratio ? ProfileJson(*tune.xbar_ratio) : ProfileJson()}},
        ProfileWriteMode::replace_or_create, nullptr, 2 * profile_max_bytes);
}
std::optional<TuneResume> take_tune_resume(const std::wstring& path) {
    std::error_code error;
    if (path.empty() || !std::filesystem::exists(path, error)) return std::nullopt;
    std::optional<TuneResume> out;
    try {
        const auto file = read_profile(path, 2 * profile_max_bytes);
        if (file.at("format") == kFormat && file.at("version") == 1) {
            out = TuneResume{file.at("uuid").get<std::string>(), file.at("slot").get<std::string>(), file.at("document"), {}};
            if (file.at("xbar_ratio").is_number()) out->xbar_ratio = file["xbar_ratio"].get<double>();
        }
    } catch (const std::exception&) { out.reset(); }
    if (!std::filesystem::remove(path, error) || error) return std::nullopt;
    return out;
}
}  // namespace druta::ui
