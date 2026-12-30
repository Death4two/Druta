// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "bios_clock_profile.h"
#include "pascal_clock_fixture.h"
#include "power_weight_receipt.h"
#include "profile_catalog.h"
#include "python_full_profile.h"
#include <cstdio>
#include <filesystem>
#include <windows.h>
using namespace druta::ui;
namespace {
int checks = 0, failures = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", what); }
}
template<class F> bool throws(F f) {
    try { f(); } catch (const std::exception&) { return true; }
    return false;
}
using D = PascalClockDomain;
using K = PascalClockKind;
PowerWeightReceipt receipt(std::vector<PascalClockEdit> edits) {
    PowerWeightReceipt r;
    r.id = "one"; r.phase = "active"; r.clocks = std::move(edits);
    return r;
}
ProfileJson full(const ProfileJson& clocks) {
    return {{"schema", 2}, {"device", {{"uuid", "GPU-1"}, {"slot", "0000:02:00.0"}}}, {"core_off_mhz", 30}, {"bios_clocks", clocks}};
}
}
int main() {
    // The fixture: XBAR ratio 95 %, SYS ratio 90 %, XBAR maximum in P0 3600.
    const auto table = inspect_pascal_clocks(test::pascal_clock_fixture());
    check(table.ok, "fixture is a clock table");
    const auto edited = [&](const std::vector<PascalClockEdit>& edits) {
        auto copy = table;
        for (const auto& edit : edits)
            for (auto& field : copy.fields) if (same_pascal_clock(field, edit)) field.current = edit.value;
        return copy;
    };
    const auto value_of = [](const BiosClockPlan& plan, D domain, int pstate) {
        for (const auto& edit : plan.edits) if (edit.domain == domain && edit.pstate == pstate) return edit.value;
        return -1;
    };

    // Save and read back.
    const auto active = receipt({{D::xbar, -1, 95, 105}, {D::sys, -1, 90, 90}, {D::tfaw, 0, 28, 29}, {D::xbar, -1, 7400, 7600, {}, K::maximum}});
    const auto saved = changed_bios_clocks(active);
    check(saved.size() == 2, "unchanged values and memory timings are not saved");
    check(same_bios_clocks(parse_bios_clocks(encode_bios_clocks(saved)), saved), "saved values survive the file");
    {
        // Every kind of BIOS power and voltage limit, as on Kepler and Maxwell cards.
        const std::vector<PascalClockEdit> limits = {{D::power_limit, 5, 250000, 300000, {}, K::state}, {D::power_limit, 5, 300000, 350000, {}, K::maximum},
            {D::current_limit, 7, 20000, 25000, {}, K::state}, {D::volt_rel, 0, 1200000, 1212500, {}, K::maximum}, {D::volt_alt, 0, 1200000, 1212500, {}, K::maximum},
            {D::volt_ov, 0, 1200000, 1212500, {}, K::maximum}, {D::volt_min, 0, 825000, 850000, {}, K::minimum},
            {D::volt_step, 42, 1100000, 1150000, {}, K::minimum}, {D::volt_state, 8, 856250, 900000, {}, K::minimum},
            {D::volt_state, 0, 1150000, 1050000, {}, K::state}, {D::mem_cl, 3, 11, 7, {}, K::state}, {D::mem_rrd, 200, 10, 9, {}, K::state}};
        const auto changed = changed_bios_clocks(receipt(limits));
        check(changed.size() == limits.size() && same_bios_clocks(parse_bios_clocks(encode_bios_clocks(changed)), changed),
              "BIOS power and voltage limits survive the file");
        PascalClockTable running; running.ok = true; running.state_targets = true;
        for (const auto& edit : limits) running.fields.push_back({edit.domain, edit.pstate, edit.expected, 0, 2000000, edit.kind});
        const auto wanted = plan_bios_clocks(changed, running, nullptr, "");
        check(wanted.edits.size() == limits.size() && wanted.problem.empty() && std::all_of(limits.begin(), limits.end(), [&](const auto& edit) {
                  return std::any_of(wanted.edits.begin(), wanted.edits.end(), [&](const auto& planned) {
                      return same_pascal_clock(planned, edit) && planned.expected == edit.expected && planned.value == edit.value; }); }),
              "loading asks for every changed power and voltage limit");
    }
    check(!same_bios_clocks(saved, {saved[0]}) && !same_bios_clocks({saved[0]}, {{D::xbar, -1, K::state, 106}}), "different values differ");
    for (const char* bad : {R"({})", R"([{"domain":"xbar","pstate":-1}])", R"([{"domain":"nothing","pstate":0,"value":1}])",
             R"([{"domain":"tfaw","pstate":0,"value":30}])", R"([{"domain":"xbar","pstate":-1,"value":1.5}])",
             R"([{"domain":"xbar","pstate":-1,"value":-4}])", R"([{"domain":"xbar","pstate":-1,"value":4294967296}])",
             R"([{"domain":"xbar","pstate":-1,"value":95,"field":"state"}])", R"([{"domain":"xbar","pstate":-1,"value":95,"other":1}])",
             R"([{"domain":"xbar","pstate":-1,"value":95},{"domain":"xbar","pstate":-1,"value":96}])"})
        check(throws([&] { (void)parse_bios_clocks(ProfileJson::parse(bad)); }), bad);

    // In a full tune.
    const auto document = full(encode_bios_clocks(saved));
    const auto description = inspect_profile(document);
    check(description.valid && std::count(description.targets.begin(), description.targets.end(), bios_clock_target) == 1, "a full tune lists its BIOS clocks");
    check(profile_bios_clocks(document) && same_bios_clocks(*profile_bios_clocks(document), saved), "a full tune asks for its BIOS clocks");
    check(!profile_bios_clocks(select_python_full_profile(document, {"clock:core"})), "an unselected part asks for nothing");
    auto older = document; older.erase("bios_clocks");
    check(!profile_bios_clocks(older), "a profile without them says nothing about the BIOS");
    check(profile_bios_clocks(full(ProfileJson::array())) && profile_bios_clocks(full(ProfileJson::array()))->empty(), "an empty list means the original BIOS");
    check(!inspect_profile(full(ProfileJson::parse(R"([{"domain":"nothing","pstate":0,"value":1}])"))).valid, "a malformed value refuses the whole profile");

    // From the original BIOS.
    const BiosClockValues ratio{{D::xbar, -1, K::state, 105}};
    auto plan = plan_bios_clocks(ratio, table, nullptr, "");
    check(plan.problem.empty() && !plan.restore && plan.edits.size() == 1 && plan.edits[0].expected == 95 && plan.edits[0].value == 105,
          "the original BIOS gets only the values that differ");
    check(plan_bios_clocks({}, table, nullptr, "").edits.empty(), "the original BIOS needs nothing for an original profile");

    // From another profile's values.
    const auto other = receipt({{D::xbar, -1, 95, 110}, {D::sys, -1, 90, 100}});
    const auto running = edited(other.clocks);
    plan = plan_bios_clocks(ratio, running, &other, "one");
    check(plan.problem.empty() && !plan.restore && plan.edits.size() == 2 && value_of(plan, D::xbar, -1) == 105 && value_of(plan, D::sys, -1) == 90,
          "values that the profile does not have go back to the original");
    check(plan_bios_clocks(changed_bios_clocks(other), running, &other, "one").edits.empty(), "the same values need no restart");
    plan = plan_bios_clocks({}, running, &other, "one");
    check(plan.problem.empty() && plan.restore && plan.edits.size() == 2, "a profile with the original BIOS removes the whole change");
    auto timings = other; timings.clocks.push_back({D::tfaw, 0, 28, 29});
    plan = plan_bios_clocks({}, running, &timings, "one");
    check(plan.problem.empty() && !plan.restore && plan.edits.size() == 2, "changed memory timings stay when the clocks go back");

    // Refusals.
    check(!plan_bios_clocks(ratio, running, &other, "").problem.empty(), "an unsettled change is not built upon");
    auto weights = PowerWeightReceipt{}; weights.id = "two";
    check(!plan_bios_clocks(ratio, table, &weights, "").problem.empty() && plan_bios_clocks({}, table, &weights, "").problem.empty(),
          "another kind of saved change is in the way only of a change");
    check(!plan_bios_clocks({{D::xbar, -1, K::state, 5000}}, table, nullptr, "").problem.empty(), "a value outside the range is refused");
    check(!plan_bios_clocks({{D::host, 3, K::state, 500}}, table, nullptr, "").problem.empty(), "a value that this BIOS lacks is refused");

    // The rest of the profile after the restart.
    const auto path = (std::filesystem::temp_directory_path() / ("druta-bios-clocks-" + std::to_string(GetCurrentProcessId()) + ".json")).wstring();
    write_bios_clock_resume(path, {"one", "GPU-1", "0000:02:00.0", "id", "Desk", true, false, document});
    const auto rest = take_bios_clock_resume(path);
    check(rest && rest->receipt == "one" && rest->uuid == "GPU-1" && rest->slot == "0000:02:00.0" && rest->id == "id" && rest->name == "Desk" &&
          rest->toolbar && !rest->restore && rest->document == document, "the rest of the profile survives the restart");
    check(!take_bios_clock_resume(path) && !std::filesystem::exists(path), "it is used once");
    write_profile(path, {{"format", "something else"}});
    check(!take_bios_clock_resume(path) && !std::filesystem::exists(path) && !take_bios_clock_resume({}), "a foreign file is dropped");

    std::printf("BIOS clock profiles: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
