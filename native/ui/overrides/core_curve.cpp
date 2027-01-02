// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core_curve.h"

#include "model_inputs.h"
#include "voltage_equations.h"

namespace druta::ui::overrides {
namespace {

// Every variable of the driver's voltage/frequency model with its limits.
Json limits_of(const Json& capture) {
    const Json& variables = member(capture, "variables");
    require(variables.is_array() && !variables.empty(), "The driver's model variables are unavailable", Fault::transient);
    Json limits = Json::object();
    for (const Json& row : variables) {
        const Json &index = member(row, "index"), &type = member(row, "type");
        require(integer_in(index, 0, 254) && integer_in(type, 0, UINT32_MAX), "The driver's model variables are malformed");
        limits[std::to_string(index.get<int>())] = {
            {"type", type}, {"minimum", member(row, "minimum")}, {"maximum", member(row, "maximum")}};
    }
    return limits;
}

Json read(dc_gpu* gpu) {
    Json capture = read_model_inputs(gpu);
    try {
        capture["equations"] = equation_digest(read_equations(gpu));
    } catch (const Error& error) {
        if (error.fault != Fault::unsupported) throw;  // a contract without equations needs none
    }
    return capture;
}
Json plan(dc_gpu* gpu, const Image& image, const Json& changes) {
    if (!changes.contains(kBoostLock)) return Json::object();
    const Json equations = core_curve_changes_equations(image.inspection) ? read_equations(gpu) : Json();
    return core_curve_contract(read_model_inputs(gpu), equations, image.inspection, changes);
}
bool is_digest(const Json& value) {
    return has_exactly(value, {"info", "control"}) && value["info"].is_string() && value["control"].is_string();
}
void validate(const Json& changes, const Json& saved) {
    require(changes.is_object() && saved.is_object() && changes.contains(kBoostLock) == !saved.empty(),
            "Saved core clock curve contract does not match the selected changes");
    if (saved.empty()) return;
    const Json& equations = member(saved, "equations");
    const bool moved = !equations.is_null();
    require(changes[kBoostLock] == true &&
                (moved ? has_exactly(saved, {"slot", "before", "after", "equations"})
                       : has_exactly(saved, {"slot", "before", "after"})) &&
                saved["slot"].is_string() && saved["before"].is_object() && saved["after"].is_object() &&
                saved["before"].size() == saved["after"].size() && (moved || saved["before"] != saved["after"]),
            "Saved core clock curve contract is malformed");
    require(!moved || (has_exactly(equations, {"before", "after"}) && is_digest(equations["before"]) &&
                       is_digest(equations["after"]) && equations["before"] != equations["after"]),
            "Saved core clock curve contract is malformed");
}
std::vector<std::string> verify(const Json& observation, const Json& saved, bool restore) {
    if (saved.empty()) return {};
    require(member(observation, "slot") == member(saved, "slot"), "The core clock curve belongs to another GPU",
            Fault::identity);
    const Json loaded = limits_of(observation), &expected = member(saved, restore ? "before" : "after");
    require(loaded == expected, "The temperature limits the driver loaded for the core clock curve differ from the "
                                "expected ones");
    if (const Json& equations = member(saved, "equations"); !equations.is_null())
        require(member(observation, "equations") == member(equations, restore ? "before" : "after"),
                "The clock equations the driver loaded differ from the expected ones");
    return {kBoostLock};
}

}  // namespace

bool core_curve_changes_equations(const Json& inspection) {
    const Json field = field_of(inspection, kBoostLock);
    return !empty(member(field, "moved_inputs")) || !empty(member(field, "rewritten_equations"));
}

namespace {
Json limits_contract(const Json& slot, const Json& before, const Json& inspection) {
    const Json& limited = member(field_of(inspection, kBoostLock), "limited_variables");
    require(limited.is_array() && (!limited.empty() || core_curve_changes_equations(inspection)), "This BIOS has no understood core clock temperature limits");
    Json after = before;
    for (const Json& one : limited) {
        const std::string index = std::to_string(one.at("index").get<int>());
        const Json& loaded = member(before, index);
        require(loaded.is_object() && loaded["minimum"] == one.at("minimum") && loaded["maximum"] == one.at("maximum"),
                "The driver's core clock temperature limits differ from the BIOS");
        after[index]["minimum"] = after[index]["maximum"] = one.at("locked");
    }
    return {{"slot", slot}, {"before", before}, {"after", after}};
}
}  // namespace

Json core_curve_contract(const Json& capture, const Json& equations, const Json& inspection, const Json& changes) {
    if (!changes.contains(kBoostLock)) return Json::object();
    require(changes[kBoostLock] == true, "Boost Lock+ is turned off by restoring the previous registry settings");
    Json contract = limits_contract(member(capture, "slot"), limits_of(capture), inspection);
    if (core_curve_changes_equations(inspection)) {
        require(member(member(equations, "identity"), "slot") == contract["slot"],
                "The core clock curve belongs to another GPU", Fault::identity);
        const Json field = field_of(inspection, kBoostLock);
        const Json moved = rewrite_equations(move_equation_inputs(equations, member(field, "moved_inputs")),
                                             member(field, "rewritten_equations"));
        contract["equations"] = {{"before", equation_digest(equations)}, {"after", equation_digest(moved)}};
    }
    return contract;
}

Json core_curve_contract_above(dc_gpu* gpu, const Json& inspection, const Json& loaded, bool equations_kept) {
    Json contract;
    if (loaded.is_null()) {
        const Json equations = core_curve_changes_equations(inspection) ? read_equations(gpu) : Json();
        contract = core_curve_contract(read_model_inputs(gpu), equations, inspection, {{kBoostLock, true}});
    } else {
        contract = limits_contract(member(loaded, "slot"), member(loaded, "before"), inspection);
        if (loaded.contains("equations")) contract["equations"] = loaded["equations"];
    }
    if (!equations_kept) {
        require(contract["before"] != contract["after"], "Apply this change first, then turn on Temp Boost");
        contract.erase("equations");
    }
    return contract;
}

bool fixes_core_curve(const Json& receipt) {
    const Json& contract = member(receipt, core_curve_family.contracts);
    const Json &before = member(contract, "before"), &after = member(contract, "after");
    if (!after.is_object() || (before == after && !contract.contains("equations"))) return false;
    for (const auto& [index, limits] : after.items())
        if (limits != member(before, index.c_str()) && member(limits, "minimum") != member(limits, "maximum")) return false;
    return true;
}

const Family core_curve_family{"core_curve_contracts", "core_curve", read, plan, validate, nullptr, verify,
                               true};

}  // namespace druta::ui::overrides
