// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The short table of BIOS limits: what it calls the stored fields, and that
// typing into it makes exactly the edit the full list would make.
#include "overrides/limits.h"

#include <algorithm>

#include "machine.h"
#include "overrides/bios_fields.h"

using namespace druta::ui;
using namespace druta::ui::overrides;
using namespace druta::ui::overrides::fixture;

namespace {

Json stored(const std::string& key, const char* label, const char* units, const Json& current, const Json& low,
            const Json& high, Json more = Json::object()) {
    Json record = {{"key", key}, {"label", label}, {"group", "Limits"}, {"units", units}, {"current", current},
                   {"minimum", low}, {"maximum", high}, {"capability", "editable"}, {"reason", ""}, {"encoding", "I"},
                   {"scale", 1}, {"mask", nullptr}, {"raw", current}};
    record.update(more);
    return record;
}
constexpr int kMost = 2147483647;
constexpr const char* kPowerRow = "Power limit, start / max";
EditorData card() {
    EditorData data;
    data.slot = kSlot;
    data.fields_read = true;
    Json fields = Json::array();
    for (const int i : {2, 7, 8}) {
        const std::string key = "power." + std::to_string(i) + ".", name = "Policy " + std::to_string(i) + " (board power) ";
        fields.push_back(stored(key + "default", (name + "default").c_str(), "mW", 575000, 0, kMost));
        fields.push_back(stored(key + "maximum", (name + "maximum").c_str(), "mW", 600000, 0, kMost));
    }
    fields.push_back(stored("clock.0.minimum", "GPC offset minimum", "MHz", -1000, -32768, 32767));
    fields.push_back(stored("clock.0.maximum", "GPC offset maximum", "MHz", 1000, -32768, 32767));
    const Json fixed = {{"explicit_selection", true}, {"upper_clamp_binding", {{"lower_uv", 900000}}}};
    fields.push_back(stored("voltage.0.REL.value", "NVVDD fixed REL equation bounds", "uV", 1110000, 1, kMost, fixed));
    fields.push_back(stored("voltage.0.ALT.addend", "NVVDD ALT constant addend", "uV", 20000, 0, kMost));
    fields.push_back(stored("voltage.0.OV.constant", "NVVDD OV constant", "uV", 1200000, 1, kMost));
    fields.push_back(stored("voltage.0.VMIN", "NVVDD constant VMIN", "uV", 800000, 1, kMost));
    fields.push_back(stored("voltage.1.VMIN", "MSVDD constant VMIN", "uV", nullptr, 1, kMost, {{"capability", "read-only"}}));
    fields.push_back(stored("voltage.0.pwm_base", "NVVDD PWM base voltage", "uV", 400000, 5000, 1275000,
                            {{"encoding", "T"}, {"step", 5000}, {"pwm_scale_uv", 900000}, {"device_maximum_uv", 1280000}}));
    data.inspection = {{"sha256", "image"}, {"fields", fields}, {"diagnostics", Json::array()}, {"family", "blackwell"}};
    data.original = Json::object();
    for (const Json& field : fields) data.original[field["key"].get<std::string>()] = field;
    data.rail_limits = {{"0", {{"reliability", 1080.0}, {"alt_reliability", 1100.0}, {"overvoltage", 1200.0}, {"vmin", 800.0}}},
                        {"1", {{"reliability", 1080.0}, {"vmin", 870.0}}}};
    return data;
}

// The row as it is now; rows are made again for every frame.
LimitRow row(Editor& editor, const std::string& label) {
    for (const LimitRow& one : limit_rows(editor))
        if (one.label == label) return one;
    CHECK_EQ(label, "a row that exists");
    return {};
}
void type(Editor& editor, const char* label, const char* text, std::size_t cell = 0) {
    const LimitRow found = row(editor, label);
    if (CHECK(cell < found.cells.size())) type_limit(editor, found.cells[cell], text);
}
std::string shown(Editor& editor, const char* label, std::size_t cell = 0) {
    const LimitRow found = row(editor, label);
    return cell < found.cells.size() ? shown_text(found.cells[cell]) : "";
}
std::string columns(const LimitRow& row) { return row.original + " | " + row.active + " | " + row.maximum; }

}  // namespace

TEST(limits_show_the_voltages_users_know) {
    Editor editor;
    editor.set_data(card());
    CHECK_EQ(columns(row(editor, "NVVDD REL")), "1080 | 1080 | 1200");
    CHECK_EQ(columns(row(editor, "NVVDD ALT/OP")), "1100 | 1100 | 1200");
    CHECK_EQ(columns(row(editor, "NVVDD OV")), "1200 | 1200 | 1280");
    CHECK_EQ(columns(row(editor, "NVVDD VMIN")), "800 | 800 | ");
    CHECK_EQ(columns(row(editor, "NVVDD PWM offset")), "0 | 0 | -875 .. +395");
    CHECK_EQ(columns(row(editor, kPowerRow)), "575 / 600 | 575 / 600 | ");
    CHECK_EQ(shown(editor, "NVVDD REL"), "1080");
    CHECK_EQ(shown(editor, "NVVDD ALT/OP"), "1100");
    // Calculated by the BIOS: shown, not offered.
    CHECK_EQ(row(editor, "MSVDD VMIN").active, "870");
    CHECK(row(editor, "MSVDD VMIN").cells.empty());
    // What this BIOS does not have is not listed.
    const auto rows = limit_rows(editor);
    CHECK(std::none_of(rows.begin(), rows.end(), [](const LimitRow& one) {
        return std::string(one.label) == "MSVDD REL" || std::string(one.label) == "Fan outputs";
    }));
    CHECK(editor.edit().empty());
}

TEST(limits_set_the_pwm_frequency_of_every_fan) {
    EditorData data = card();
    for (int i = 0; i < 4; ++i) {
        const std::string key = "fan." + std::to_string(i) + ".pwm_hz";
        const Json field = stored(key, "PWM frequency", "Hz", 25000, 1, 65535);
        data.inspection["fields"].push_back(field);
        data.original[key] = field;
    }
    Editor editor;
    editor.set_data(std::move(data));
    type(editor, "PWM frequency", "26000");
    CHECK_EQ(editor.edit().dump(),
             R"({"changes":{"fan.0.pwm_hz":26000,"fan.1.pwm_hz":26000,"fan.2.pwm_hz":26000,"fan.3.pwm_hz":26000}})");
}

TEST(limits_store_what_the_bios_expects) {
    Editor editor;
    editor.set_data(card());
    type(editor, "NVVDD REL", "1050");
    CHECK_EQ(editor.edit().dump(), R"({"changes":{"voltage.0.REL.value":1050000}})");
    // ALT is stored above REL and moves with it until it is typed.
    CHECK_EQ(shown(editor, "NVVDD ALT/OP"), "1070");
    type(editor, "NVVDD ALT/OP", "1100");
    CHECK_EQ(editor.edit().dump(), R"({"changes":{"voltage.0.ALT.addend":50000,"voltage.0.REL.value":1050000}})");
    type(editor, "NVVDD ALT/OP", "1040");
    CHECK(limit_problem(row(editor, "NVVDD ALT/OP").cells[0]).find("Allowed: 1050 to ") == 0);
    CHECK(!editor.can_preview());
    // Back at the value the driver uses nothing is sent for REL.
    type(editor, "NVVDD REL", "1080");
    type(editor, "NVVDD ALT/OP", "1100");
    CHECK(editor.edit().empty());

    type(editor, "NVVDD PWM offset", "+10");
    CHECK_EQ(editor.edit().dump(), R"({"changes":{"voltage.0.pwm_base":390000}})");
    CHECK_EQ(shown(editor, "NVVDD PWM offset"), "10");
    type(editor, "NVVDD PWM offset", "400");
    CHECK_EQ(limit_problem(row(editor, "NVVDD PWM offset").cells[0]), "Allowed: -875 to 395 mV.");
    type(editor, "NVVDD PWM offset", "3");
    CHECK(limit_problem(row(editor, "NVVDD PWM offset").cells[0]).find("steps of 5 mV") != std::string::npos);
    type(editor, "NVVDD PWM offset", "");
    CHECK(limit_problem(row(editor, "NVVDD PWM offset").cells[0]).find("Enter a number") == 0);
    reset_limit(editor, row(editor, "NVVDD PWM offset").cells[0]);
    CHECK(editor.edit().empty() && !editor.problems());
}

TEST(limits_set_every_board_power_policy) {
    Editor editor;
    editor.set_data(card());
    type(editor, kPowerRow, "700");
    CHECK_EQ(shown(editor, kPowerRow, 1), "600");
    raise_maximum(editor, row(editor, kPowerRow));
    CHECK_EQ(editor.edit().dump(),
             R"({"changes":{"power.2.default":700000,"power.2.maximum":700000,"power.7.default":700000,)"
             R"("power.7.maximum":700000,"power.8.default":700000,"power.8.maximum":700000}})");
    type(editor, kPowerRow, "500");
    raise_maximum(editor, row(editor, kPowerRow));
    CHECK_EQ(shown(editor, kPowerRow, 1), "700");
    for (const LimitCell& cell : row(editor, kPowerRow).cells) reset_limit(editor, cell);
    CHECK(editor.edit().empty());
}

TEST(limits_warn_above_what_the_card_can_use) {
    Editor editor;
    editor.set_data(card());
    CHECK(!limit_ceiling_exceeded(row(editor, "NVVDD REL"), "1200"));
    CHECK(limit_ceiling_exceeded(row(editor, "NVVDD REL"), "1210"));
    type(editor, "NVVDD OV", "1250");  // the room of the edit itself counts
    CHECK(!limit_ceiling_exceeded(row(editor, "NVVDD REL"), "1210"));
    CHECK(limit_ceiling_exceeded(row(editor, "NVVDD OV"), "1300"));
}

TEST(limits_name_what_needs_its_own_restart) {
    Editor editor;
    editor.set_data(card());
    type(editor, "NVVDD REL", "1050");
    type(editor, "NVVDD OV", "1190");
    type(editor, "NVVDD ALT/OP", "1100");
    type(editor, kPowerRow, "590");
    CHECK_EQ(std::string(separate_edits(editor)), "");
    type(editor, "NVVDD VMIN", "810");
    CHECK(std::string(separate_edits(editor)).find("Apply VMIN alone") == 0);
}

TEST(limits_keep_the_originals_apart_from_an_active_override) {
    EditorData data = card();
    data.receipt = {{"id", "old"}, {"state", "active"}};
    data.original["voltage.0.pwm_base"]["current"] = 400000;
    for (Json& field : data.inspection["fields"]) {
        if (field["key"] == "voltage.0.pwm_base") field["current"] = 390000;
        if (field["key"] == "voltage.0.REL.value") field["current"] = 1050000;
    }
    data.rail_limits["0"]["reliability"] = 1050.0;
    data.rail_limits["0"]["alt_reliability"] = 1070.0;
    Editor editor;
    editor.set_data(data);
    CHECK_EQ(columns(row(editor, "NVVDD PWM offset")), "0 | 10 | -875 .. +395");
    type(editor, "NVVDD PWM offset", "0");
    CHECK_EQ(editor.edit().dump(), R"({"changes":{"voltage.0.pwm_base":400000}})");
    // The driver's REL before the override is not known; it is not claimed.
    CHECK_EQ(columns(row(editor, "NVVDD REL")), "-- | 1050 | 1200");

    // Without the original or the driver's limits the stored values remain.
    data.original = nullptr;
    data.rail_limits = nullptr;
    Editor bare;
    bare.set_data(data);
    CHECK_EQ(columns(row(bare, "NVVDD ALT/OP above REL")), "-- | 20 | ");
    type(bare, "NVVDD ALT/OP above REL", "30");
    CHECK_EQ(bare.edit().dump(), R"({"changes":{"voltage.0.ALT.addend":30000}})");
}

TEST(limits_read_the_original_bios_behind_every_override) {
    Machine machine;
    const Bytes stock = machine.running;
    const auto original = [&](const char* key) {
        const Json receipt = active_receipt(machine, machine.resolve(machine.card.gpu));
        const Json fields = original_fields(machine, receipt, inspect_bios(machine.running));
        return fields.is_null() ? "unknown" : member(member(fields, key), "current").dump();
    };
    CHECK_EQ(original("voltage.0.OV.constant"), "1200000");
    machine.apply(kStartupEdit);  // this one leaves the BIOS alone
    CHECK_EQ(original("voltage.0.OV.constant"), "1200000");
    machine.apply(kCeiling);
    machine.apply(kPowerEdit);
    CHECK(machine.running != stock);
    CHECK_EQ(original("voltage.0.OV.constant"), "1200000");
    CHECK_EQ(original("power.2.maximum"), "450000");
    // An older receipt has no image beside it.
    for (const auto& file : std::filesystem::directory_iterator(machine.directory()))
        if (file.path().extension() == ".rom") std::filesystem::remove(file.path());
    CHECK_EQ(original("power.2.maximum"), "unknown");
}
