// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "limits.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>

#include "driver_flags.h"
#include "voltage_requests.h"

namespace druta::ui::overrides {
namespace {

constexpr const char kNothing[] = "--";

std::string plain(double value) {
    char out[64];
    std::snprintf(out, sizeof(out), "%.10g", std::round(value * 1e6) / 1e6 + 0.0);
    return out;
}
std::optional<double> number(const std::string& text) {
    const auto from = text.find_first_not_of(" \t"), to = text.find_last_not_of(" \t");
    if (from == std::string::npos) return {};
    const char *first = text.data() + from, *last = text.data() + to + 1;
    if (last - first > 1 && *first == '+' && first[1] != '-') ++first;
    double value = 0;
    const auto parsed = std::from_chars(first, last, value);
    if (parsed.ec != std::errc() || parsed.ptr != last || !std::isfinite(value)) return {};
    return value;
}
std::optional<double> scaled(const Json& value, double factor) {
    if (!is_number(value)) return {};
    return value.get<double>() / factor;
}

struct Rows {
    Editor& editor;
    std::vector<LimitRow> out;

    EditorField* editable(const std::string& key) const {
        EditorField* field = editor.find(key);
        return field && field->editable ? field : nullptr;
    }
    // The value before Druta's overrides, in displayed units.
    std::optional<double> original(const EditorField& field) const {
        const Json& all = editor.data().original;
        return all.is_object() ? scaled(member(member(all, field.key), "current"), field.factor) : std::nullopt;
    }
    std::optional<LimitCell> cell(const std::vector<std::string>& keys) const {
        LimitCell one;
        for (const std::string& key : keys)
            if (EditorField* field = editable(key)) one.fields.push_back(field);
        return one.fields.empty() ? std::nullopt : std::optional(std::move(one));
    }
    static std::string listed(const std::vector<std::optional<double>>& values) {
        std::string text;
        for (const auto& value : values) text += (text.empty() ? "" : " / ") + (value ? plain(*value) : kNothing);
        return text;
    }
    // A row of stored values: one of them, or two that belong together.
    void stored(const char* group, const char* label, const char* hint, const std::vector<std::vector<std::string>>& keys) {
        LimitRow row{group, label, hint, {}, {}, {}, {}, {}, {}};
        std::vector<std::optional<double>> before, now;
        for (const auto& same_value : keys) {
            auto one = cell(same_value);
            if (!one) return;
            before.push_back(original(one->field()));
            now.push_back(scaled(member(one->field().record, "current"), one->field().factor));
            row.unit = one->field().unit;
            row.cells.push_back(std::move(*one));
        }
        row.original = listed(before);
        row.active = listed(now);
        out.push_back(std::move(row));
    }

    void rail(int index, bool msvdd) {
        const std::string key = "voltage." + std::to_string(index) + ".";
        const Json& driver = member(editor.data().rail_limits, std::to_string(index));
        const auto driven = [&](const char* name) { return scaled(member(driver, name), 1); };
        const auto text = [](const std::optional<double>& value) { return value ? plain(*value) : std::string(kNothing); };
        const auto rel = cell({key + "REL.value"}), alt = cell({key + "ALT.addend"}), ov = cell({key + "OV.constant"}),
                   vmin = cell({key + "VMIN"});
        const auto rel_now = driven("reliability");
        // The driver holds both REL and ALT below OV, also the OV of this draft.
        const auto cap = ov ? number(ov->field().text) : driven("overvoltage");
        const bool untouched = rel && original(rel->field()) == scaled(member(rel->field().record, "current"), rel->field().factor);

        if (rel && rel_now) {
            LimitRow row{"Voltage", msvdd ? "MSVDD REL" : "NVVDD REL",
                         "The highest voltage without voltage boost. The BIOS calculates it from the temperature and "
                         "the chip; a value set here is fixed. Live offsets are not included.",
                         {*rel}, untouched ? plain(*rel_now) : kNothing, plain(*rel_now), text(cap), cap, rel->field().unit};
            row.cells[0].active = rel_now;
            out.push_back(std::move(row));
        }
        if (alt) {
            LimitRow row{"Voltage", msvdd ? "MSVDD ALT/OP" : "NVVDD ALT/OP",
                         "The highest voltage with voltage boost at 100 %. The BIOS stores it as a distance to REL, so "
                         "it moves when REL moves.",
                         {*alt}, kNothing, {}, {}, {}, alt->field().unit};
            const auto added = scaled(member(alt->field().record, "current"), alt->field().factor), before = original(alt->field());
            if (rel_now) {
                const auto drafted = rel && rel->field().selected ? number(rel->field().text) : std::nullopt;
                row.cells[0].shift = drafted.value_or(*rel_now);
                row.active = plain(driven("alt_reliability").value_or(*rel_now + *added));
                if (before && untouched) row.original = plain(*rel_now + *before);
                row.maximum = text(cap);
                row.ceiling = cap;
            } else {  // without the driver's REL only the distance is known
                row.label = msvdd ? "MSVDD ALT/OP above REL" : "NVVDD ALT/OP above REL";
                row.original = text(before);
                row.active = text(added);
            }
            out.push_back(std::move(row));
        }
        if (ov) {
            LimitRow row{"Voltage", msvdd ? "MSVDD OV" : "NVVDD OV",
                         "The limit above both others. Nothing the driver asks for goes over it.",
                         {*ov}, text(original(ov->field())), text(scaled(member(ov->field().record, "current"), ov->field().factor)),
                         {}, {}, ov->field().unit};
            if (const EditorField* base = editor.find(key + "pwm_base"))
                row.ceiling = scaled(member(base->record, "device_maximum_uv"), ov->field().factor);
            row.maximum = text(row.ceiling);
            out.push_back(std::move(row));
        }
        const char *vmin_label = msvdd ? "MSVDD VMIN" : "NVVDD VMIN", *vmin_hint = "The lowest voltage the driver uses.";
        if (vmin) {
            out.push_back({"Voltage", vmin_label, vmin_hint, {*vmin}, text(original(vmin->field())),
                           text(scaled(member(vmin->field().record, "current"), vmin->field().factor)), {}, {},
                           vmin->field().unit});
        } else if (const auto now = driven("vmin"); now && editor.find(key + "VMIN")) {
            out.push_back({"Voltage", vmin_label, vmin_hint, {}, tr("Calculated"), plain(*now), {}, {}, {},
                           "this BIOS calculates VMIN from other equations"});
        }
    }
    void regulator(int index, bool msvdd) {
        auto base = cell({"voltage." + std::to_string(index) + ".pwm_base"});
        if (!base) return;
        const EditorField& field = base->field();
        const auto now = scaled(member(field.record, "current"), field.factor);
        const auto before = original(field);
        const double zero = before.value_or(*now);
        base->sign = -1;
        base->shift = zero;
        LimitRow row{"Voltage", msvdd ? "MSVDD PWM offset" : "NVVDD PWM offset",
                     "Added to every voltage by the regulator itself. The voltages Druta and other programs show do not "
                     "change, so check it with the measured voltage or a meter. Start with one or two steps.",
                     {*base}, before ? "0" : kNothing, before ? plain(zero - *now) : kNothing, {}, {}, field.unit};
        const auto low = scaled(member(field.record, "minimum"), field.factor),
                   high = scaled(member(field.record, "maximum"), field.factor);
        if (low && high) row.maximum = plain(zero - *high) + " .. +" + plain(zero - *low);
        out.push_back(std::move(row));
    }
    void build() {
        constexpr const char *kClocks = "Clocks", *kPower = "Power and current", *kVoltage = "Voltage", *kFans = "Fans";
        constexpr const char* clocks[] = {"Core offset, min / max", "XBAR offset, min / max", "Memory offset, min / max",
                                             "SYS offset, min / max", "Video offset, min / max"};
        constexpr const char* clock_names[] = {"GPC", "XBAR", "DRAM", "SYS", "VID"};
        for (int i = 0; i < 5; ++i) {
            const std::string key = "clock." + std::to_string(i) + ".";
            const EditorField* field = editor.find(key + "maximum");
            if (!field || field->label.rfind(std::string(clock_names[i]) + " ", 0) != 0) continue;
            stored(kClocks, clocks[i], "The lowest and the highest offset the driver accepts for this clock. It does not "
                   "change the clock itself.", {{key + "minimum"}, {key + "maximum"}});
        }
        const auto policy = [&](const char* label, const char* purpose, const char* hint, std::vector<int> policies) {
            std::vector<std::string> normal, highest;
            for (const int i : policies) {
                const std::string key = "power." + std::to_string(i) + ".";
                const EditorField* field = editor.find(key + "maximum");
                if (!field || field->label.find(purpose) == std::string::npos) continue;
                normal.push_back(key + "default");
                highest.push_back(key + "maximum");
            }
            stored(kPower, label, hint, {normal, highest});
        };
        policy("Power limit, start / max", "(board power)", "The power limit at start and the highest one the power slider allows. All "
               "three board power policies take the same values.", {2, 7, 8});
        policy("Board input current, start / max", "(board input current)", "The limit of the current from the power connectors at "
               "start, and the highest one the driver accepts.", {9});
        policy("NVVDD current, start / max", "(NVVDD current)", "The core current limit at start, and the highest one the driver "
               "accepts.", {13});
        policy("MSVDD current, start / max", "(MSVDD current)", "The memory system current limit at start, and the highest one the "
               "driver accepts.", {14});

        rail(0, false);
        rail(1, true);
        if (EditorField* startup = editable(std::string("startup.") + kStartupField)) {
            LimitCell one;
            one.fields.push_back(startup);
            out.push_back({kVoltage, "Black-screen fix", "Lowers REL of the affected rail by 50 mV when the GPU starts. "
                           "NVIDIA added it against black screens.", {one}, {}, startup->stored, {}, {}, {}});
        }
        if (auto speedo = cell({"registry.RMHwSpeedoOverride"})) {
            const EditorField& field = speedo->field();
            const auto raw = scaled(member(field.record, "raw_hardware"), 1), highest = scaled(member(field.record, "maximum"), 1);
            LimitRow row{kVoltage, "Speedo", "How fast the driver takes this chip to be. A higher value usually makes it ask "
                         "for less voltage at the same clock.", {*speedo}, raw && *raw > 0 ? plain(*raw) : kNothing, field.initial,
                         highest ? plain(std::floor(*highest)) : kNothing, {}, {}};
            out.push_back(std::move(row));
        }
        regulator(0, false);
        regulator(1, true);

        if (const EditorField* channels = editor.find("fan.channels"); channels && channels->editable)
            stored(kFans, "Fan outputs", "The number of fan outputs the driver controls. A fan on an output that is "
                   "switched off may stop or run at full speed.", {{"fan.channels"}});
        stored(kFans, "PWM frequency", "Of the signal that sets the fan speed, for all fans.",
               {{"fan.0.pwm_hz", "fan.1.pwm_hz", "fan.2.pwm_hz", "fan.3.pwm_hz"}});
    }
};

}  // namespace

std::vector<LimitRow> limit_rows(Editor& editor) {
    Rows rows{editor, {}};
    rows.build();
    return std::move(rows.out);
}

std::string shown_text(const LimitCell& cell) {
    const EditorField& field = cell.field();
    if (cell.active && !field.selected) return plain(*cell.active);
    if (!cell.converted()) return field.text;
    const auto value = number(field.text);
    return value ? plain(cell.sign * *value + cell.shift) : field.text;
}
void type_limit(Editor& editor, const LimitCell& cell, const std::string& text) {
    const auto value = number(text);
    const std::string stored = cell.converted() && value ? plain((*value - cell.shift) / cell.sign) : text;
    for (EditorField* field : cell.fields) {
        if (cell.active && value && *value == *cell.active) {
            if (field->selected) editor.reset(*field);
            continue;
        }
        if (field->explicit_selection && !field->selected) editor.set_selected(*field, true);
        if (field->text != stored) editor.set_text(*field, stored);
    }
}
void reset_limit(Editor& editor, const LimitCell& cell) {
    for (EditorField* field : cell.fields)
        if (!field->value.is_null() || !field->problem.empty()) editor.reset(*field);
}
bool limit_ceiling_exceeded(const LimitRow& row, const std::string& shown) {
    const auto value = number(shown);
    return row.ceiling && value && *value > *row.ceiling;
}
bool limit_changed(const LimitCell& cell) {
    return std::any_of(cell.fields.begin(), cell.fields.end(),
                       [](const EditorField* field) { return !field->value.is_null() || !field->problem.empty(); });
}
std::string limit_problem(const LimitCell& cell) {
    for (const EditorField* field : cell.fields) {
        if (field->problem.empty()) continue;
        const auto value = number(field->text), low = scaled(member(field->record, "minimum"), field->factor),
                   high = scaled(member(field->record, "maximum"), field->factor);
        if (!cell.converted() || !value || !low || !high || (*low <= *value && *value <= *high)) return field->problem;
        const double one = cell.sign * *low + cell.shift, other = cell.sign * *high + cell.shift;
        char out[256];
        std::snprintf(out, sizeof(out), tr("Allowed: %s to %s %s."), plain(std::min(one, other)).c_str(),
                      plain(std::max(one, other)).c_str(), tr(field->unit.c_str()));
        return out;
    }
    return {};
}
const char* separate_edits(Editor& editor) {
    bool startup = false, driver = false, limits = false, vmin = false;
    for (const EditorSection& section : editor.sections())
        for (const EditorField& field : section.fields) {
            if (field.value.is_null()) continue;
            const auto starts = [&](const char* prefix) { return field.key.rfind(prefix, 0) == 0; };
            const auto has = [&](const char* part) { return field.key.find(part) != std::string::npos; };
            startup |= starts("startup.");
            driver |= starts("registry.") || starts("flag.") || starts("pstate.") || starts("clockvf.");
            vmin |= starts("voltage.") && has(".VMIN");
            limits |= starts("voltage.") && (has(".REL.") || has(".ALT.") || has(".OV."));
        }
    if (startup && editor.edited() > 1) return "Apply the black-screen fix alone, then the other values.";
    if (driver && limits) return "Apply Speedo and driver settings alone, then REL, ALT/OP and OV.";
    if (vmin && limits) return "Apply VMIN alone, then REL, ALT/OP and OV.";
    return "";
}
void raise_maximum(Editor& editor, const LimitRow& row) {
    if (row.cells.size() != 2) return;
    const auto low = number(shown_text(row.cells[0])), high = number(shown_text(row.cells[1]));
    if (low && high && *low > *high) type_limit(editor, row.cells[1], plain(*low));
}

}  // namespace druta::ui::overrides
