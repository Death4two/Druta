// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tune_resume.h"
#include "profile_catalog.h"
#include "session.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <windows.h>
using namespace druta::ui;
namespace {
int checks = 0, failures = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", what); }
}
ControlState state(double current, double low, double high, double stock) {
    ControlState one;
    one.current = current; one.low = low; one.high = high; one.stock = stock;
    return one;
}
ControlState& control(SessionSnapshot& s, ControlId id) { return s.data.controls[static_cast<std::size_t>(id)]; }
AdvancedControl row(AdvancedKind kind, std::uint32_t domain, const char* label, ControlState value) {
    AdvancedControl one;
    one.id.kind = kind; one.id.domain = domain; one.label = label; one.state = value; one.tested_pattern = true;
    return one;
}
SessionSnapshot card() {
    SessionSnapshot s;
    s.selected_slot = "0000:02:00.0";
    std::snprintf(s.data.identity.uuid, sizeof s.data.identity.uuid, "GPU-1");
    control(s, ControlId::core) = state(200, -1000, 1000, 0);
    control(s, ControlId::memory) = state(3999, -1000, 4000, 0);
    control(s, ControlId::power) = state(600, 400, 600, 575);
    s.data.advanced_controls = {row(AdvancedKind::clock_domain, 1, "XBAR", state(50, -500, 500, 0)),
                                row(AdvancedKind::xbar_ratio, 0, "XBAR/SYS ratio", state(1.1, 0.8, 1.2, 1.0))};
    return s;
}
ProfileJson tune() {
    return {{"schema", 2}, {"device", {{"uuid", "GPU-1"}, {"slot", "0000:02:00.0"}}}, {"core_off_mhz", 200}, {"mem_off_units", 7998},
            {"mem_off_true_mhz", 3999}, {"mem_off_scale", 2}, {"power_limit_mw", 600000}, {"clock_domain_offsets_mhz", {{"1", 50}, {"2", 0}}},
            {"volt_boost_pct", 100}, {"fan_manual", false}, {"bios_clocks", ProfileJson::array()}};
}
bool has(const TuneResume& one, const char* key) { return !one.document.is_null() && one.document.contains(key); }
bool names(const std::vector<std::string>& list, const char* name) { return std::find(list.begin(), list.end(), name) != list.end(); }
}
int main() {
    const auto before = card();
    auto kept = tune_for_restart(tune(), before);
    check(has(kept, "core_off_mhz") && has(kept, "mem_off_true_mhz") && has(kept, "power_limit_mw") && has(kept, "volt_boost_pct"),
          "everything that was set comes back");
    check(!has(kept, "bios_clocks") && !has(kept, "fan_manual"), "BIOS values and an automatic fan are left alone");
    check(kept.document["clock_domain_offsets_mhz"].size() == 1, "an offset of 0 is not set");
    check(kept.xbar_ratio == 1.1, "the ratio, which no profile holds, is kept beside it");
    check(inspect_profile(kept.document).valid, "the rest is still a profile that loads");

    // A card at its own settings has nothing to bring back.
    auto stock = card();
    control(stock, ControlId::power).current = 575;
    stock.data.advanced_controls[1].state.current = 1.0;
    auto plain = tune();
    plain["core_off_mhz"] = 0; plain["mem_off_units"] = 0; plain["mem_off_true_mhz"] = 0; plain["volt_boost_pct"] = 0;
    plain["power_limit_mw"] = 575000; plain["clock_domain_offsets_mhz"] = {{"1", 0}};
    check(tune_for_restart(plain, stock).empty(), "stock settings leave nothing to set");

    // New voltage requests of the change itself win over the old ones.
    check(!has(tune_for_restart(tune(), before, {true, false}), "volt_boost_pct"), "the voltage is left to the change");

    // Ranges that the change lowered, and a clock that is gone.
    auto now = card();
    control(now, ControlId::memory).high = 3000;
    now.data.advanced_controls.clear();
    auto fitted = kept;
    const auto left = fit_tune(fitted, now);
    check(names(left, "memory offset") && names(left, "XBAR/SYS ratio") && left.size() == 3, "what does not fit is named");
    check(has(fitted, "core_off_mhz") && has(fitted, "power_limit_mw") && !has(fitted, "mem_off_units") && !fitted.xbar_ratio,
          "the others are still set");
    fitted = kept;
    check(fit_tune(fitted, before).empty() && fitted.document == kept.document, "an unchanged card takes all of it");

    // The file is used once, also when it is damaged.
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const auto path = std::filesystem::path(temp) / (L"druta-tune-resume-" + std::to_wstring(GetCurrentProcessId()) + L".json");
    write_tune_resume(path.wstring(), kept);
    const auto back = take_tune_resume(path.wstring());
    check(back && back->document == kept.document && back->uuid == "GPU-1" && back->slot == kept.slot && back->xbar_ratio == 1.1, "the file reads back");
    check(!std::filesystem::exists(path) && !take_tune_resume(path.wstring()), "and is gone after the first use");
    std::ofstream(path) << "{";
    check(!take_tune_resume(path.wstring()) && !std::filesystem::exists(path), "a damaged one is removed");
    check(!take_tune_resume(L""), "no folder, no file");
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
