// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "bios_clock_profile.h"
#include "power_weight_receipt.h"
#include "profile_catalog.h"
#include "python_full_profile.h"
#include <algorithm>
#include <climits>
#include <filesystem>
#include <stdexcept>
namespace druta::ui {
namespace {
void need(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
int integer(const ProfileJson& value, int low, int high) {
    need(value.is_number_integer(), "A BIOS clock needs whole numbers");
    const bool fits = value.is_number_unsigned() ? value.get<uint64_t>() <= static_cast<uint64_t>(high)
                                                 : value.get<int64_t>() >= low && value.get<int64_t>() <= high;
    need(fits, "A BIOS clock is out of range");
    return value.get<int>();
}
std::string field_text(const PascalClockDomain domain, int pstate, PascalClockKind kind) {
    std::string text = pascal_clock_key(domain);
    if (const auto* name = pascal_clock_kind_key(kind)) text += std::string(" ") + name;
    return text + (pstate < 0 ? " for all states" : " " + std::to_string(pstate));
}
bool timing_edits(const PowerWeightReceipt& receipt) {
    return std::any_of(receipt.clocks.begin(), receipt.clocks.end(),
                       [](const auto& edit) { return pascal_timing_field(edit.domain) != nullptr; });
}
template<class Rows, class Field>
auto find_field(const Rows& rows, const Field& field) {
    return std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return same_pascal_clock(row, field); });
}
}

ProfileJson encode_bios_clocks(const BiosClockValues& values) {
    auto out = ProfileJson::array();
    for (const auto& value : values) {
        ProfileJson row = {{"domain", pascal_clock_key(value.domain)}, {"pstate", value.pstate}, {"value", value.value}};
        if (const auto* kind = pascal_clock_kind_key(value.kind)) row["field"] = kind;
        out.push_back(std::move(row));
    }
    return out;
}

BiosClockValues parse_bios_clocks(const ProfileJson& rows) {
    need(rows.is_array() && rows.size() <= 4096, "BIOS clocks must be a list");
    BiosClockValues out;
    for (const auto& row : rows) {
        need(row.is_object() && row.contains("domain") && row.contains("pstate") && row.contains("value") &&
             row.size() == (row.contains("field") ? 4u : 3u) && row["domain"].is_string(), "Invalid BIOS clock entry");
        const auto domain = pascal_clock_domain(row["domain"].get<std::string>());
        need(domain && !pascal_timing_field(*domain), "Unknown BIOS clock");
        auto kind = PascalClockKind::state;
        if (row.contains("field")) {
            need(row["field"].is_string(), "Invalid BIOS clock field");
            const auto found = pascal_clock_kind(row["field"].get<std::string>());
            need(found.has_value(), "Unknown BIOS clock field");
            kind = *found;
        }
        const BiosClockValue value{*domain, integer(row["pstate"], -1, 254), kind, integer(row["value"], 0, INT32_MAX)};
        need(find_field(out, value) == out.end(), "Duplicate BIOS clock");
        out.push_back(value);
    }
    return out;
}

BiosClockValues changed_bios_clocks(const PowerWeightReceipt& receipt) {
    BiosClockValues out;
    for (const auto& edit : receipt.clocks)
        if (!pascal_timing_field(edit.domain) && edit.value != edit.expected)
            out.push_back({edit.domain, edit.pstate, edit.kind, edit.value});
    return out;
}

bool same_bios_clocks(const BiosClockValues& a, const BiosClockValues& b) {
    return a.size() == b.size() && std::all_of(a.begin(), a.end(), [&](const auto& value) {
        const auto other = find_field(b, value);
        return other != b.end() && other->value == value.value;
    });
}

std::optional<BiosClockValues> profile_bios_clocks(const ProfileJson& document) {
    std::optional<BiosClockValues> out;
    for (const auto& component : flatten_profile_collection(document)) {
        if (!is_python_full_profile(component.document)) continue;
        const auto targets = describe_python_full_profile(component.document).targets;
        if (std::find(targets.begin(), targets.end(), bios_clock_target) == targets.end()) continue;
        need(!out, "Two parts of this profile set the BIOS clocks");
        out = parse_bios_clocks(python_full_source(component.document).at("bios_clocks"));
    }
    return out;
}

BiosClockPlan plan_bios_clocks(const BiosClockValues& wanted, const PascalClockTable& table,
                               const PowerWeightReceipt* active, const std::string& verified) {
    BiosClockPlan plan;
    const auto* clocks = active && active->is_pascal_clocks() ? active : nullptr;
    for (const auto& value : wanted)
        if (find_field(table.fields, value) == table.fields.end()) {
            plan.problem = "The running BIOS has no value for " + field_text(value.domain, value.pstate, value.kind) + ".";
            return plan;
        }
    for (const auto& field : table.fields) {
        int target = field.current;
        if (const auto value = find_field(wanted, field); value != wanted.end()) target = value->value;
        else if (clocks)
            if (const auto edit = find_field(clocks->clocks, field); edit != clocks->clocks.end()) target = edit->expected;
        if (target == field.current) continue;
        if (target < field.minimum || target > field.maximum) {
            plan.problem = "The profile's " + field_text(field.domain, field.pstate, field.kind) + " is outside the range of the running BIOS.";
            plan.edits.clear();
            return plan;
        }
        plan.edits.push_back({field.domain, field.pstate, field.current, target, {}, field.kind});
    }
    if (plan.edits.empty()) return plan;
    if (active && !clocks) plan.problem = "Another saved BIOS change is active on this card. Restore it first.";
    else if (clocks && clocks->id != verified)
        plan.problem = "The last BIOS clock change is not settled. Verify or restore it first.";
    else if (clocks && wanted.empty() && !timing_edits(*clocks)) plan.restore = true;
    else if (const auto* conflict = pascal_clock_conflict(table.fields, plan.edits)) plan.problem = conflict;
    return plan;
}

void write_bios_clock_resume(const std::wstring& path, const BiosClockResume& r) {
    write_profile(path, {{"format", "druta-bios-clock-resume"}, {"version", 1}, {"receipt", r.receipt}, {"uuid", r.uuid},
        {"slot", r.slot}, {"id", r.id}, {"name", r.name}, {"toolbar", r.toolbar}, {"restore", r.restore}, {"document", r.document}},
        ProfileWriteMode::replace_or_create, nullptr, 2 * profile_max_bytes);
}

std::optional<BiosClockResume> take_bios_clock_resume(const std::wstring& path) {
    std::error_code error;
    if (path.empty() || !std::filesystem::exists(path, error)) return std::nullopt;
    std::optional<BiosClockResume> out;
    try {
        const auto file = read_profile(path, 2 * profile_max_bytes);
        if (file.at("format") == "druta-bios-clock-resume" && file.at("version") == 1)
            out = BiosClockResume{file.at("receipt").get<std::string>(), file.at("uuid").get<std::string>(),
                file.at("slot").get<std::string>(), file.at("id").get<std::string>(), file.at("name").get<std::string>(),
                file.at("toolbar").get<bool>(), file.at("restore").get<bool>(), file.at("document")};
    } catch (const std::exception&) {}
    if (!std::filesystem::remove(path, error) || error) return std::nullopt;
    return out;
}
}
