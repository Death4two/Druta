// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "radeon_view.h"
#include "translations.h"
#include "theme.h"
#include "classic_layout.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace druta::ui {
void sync_radeon_view(RadeonViewState& state, const RadeonData& data, uint64_t generation) {
    if (state.generation != generation) { state = {}; state.generation = generation; }
    for (auto edit = state.edits.begin(); edit != state.edits.end();) {
        const auto row = data.settings.find(edit->first);
        const bool landed = row != data.settings.end() && row->second.current == edit->second;
        // A failed read keeps the last settings, and the edits with them. A field that is gone for good takes its edit along.
        edit = landed || (row == data.settings.end() && !data.stale) ? state.edits.erase(edit) : std::next(edit);
    }
    for (size_t i = 0; i < state.clocks.size(); ++i) {
        auto& draft = state.clocks[i];
        const auto& clock = data.clocks[i];
        if (!clock.range) { draft = {}; continue; }
        const auto asked = clock.requested.value_or(SmuLimits{});
        if (draft.edited && clock.requested && radeon_clock_edit(draft, *clock.range) == asked) draft.edited = false;
        if (draft.edited) continue;
        draft.low = asked.low.value_or(clock.range->low);
        draft.high = asked.high.value_or(clock.range->high);
    }
    for (auto edit = state.offsets.begin(); edit != state.offsets.end();) {
        const auto& now = data.rails[static_cast<size_t>(edit->first)].offset;
        edit = !now || *now == edit->second ? state.offsets.erase(edit) : std::next(edit);
    }
    if (const auto now = data.current_scale(); !now || now == state.current_scale) state.current_scale.reset();
}
void edit_rail_offset(RadeonViewState& state, const RadeonData& data, Rail rail, int millivolts) {
    const auto& now = data.rails[static_cast<size_t>(rail)].offset;
    if (!now) return;
    const auto range = rail_offset_range(rail);
    millivolts = std::clamp(static_cast<int>(std::lround(millivolts / static_cast<double>(regulator_offset_step))) * regulator_offset_step, range.low, range.high);
    if (millivolts == *now) state.offsets.erase(rail); else state.offsets[rail] = millivolts;
}
void edit_current_scale(RadeonViewState& state, const RadeonData& data, int percent) {
    const auto now = data.current_scale();
    if (!now) return;
    percent = std::clamp(percent, regulator_scale_low, regulator_scale_high);
    if (percent == *now) state.current_scale.reset(); else state.current_scale = percent;
}
bool radeon_field_in(RadeonPart part, int field) {
    const bool fan = od8::is_fan_curve(field) || field == od8::zero_rpm || field == od8::zero_rpm_stop;
    if (field == od8::memory_timing) return part == RadeonPart::timings;
    return part == RadeonPart::fan ? fan : part == RadeonPart::clocks && !fan;
}
void edit_radeon(RadeonViewState& state, const RadeonData& data, int field, int value) {
    const auto row = data.settings.find(field);
    if (row == data.settings.end()) return;
    value = std::clamp(value, row->second.low, row->second.high);
    if (value == row->second.current) state.edits.erase(field); else state.edits[field] = value;
}
std::vector<RadeonChange> radeon_edits(const RadeonViewState& state, const RadeonData& data, RadeonPart part, std::string& wrong) {
    std::vector<RadeonChange> out;
    wrong.clear();
    auto wanted = data.settings;
    bool curve = false;
    for (const auto& [field, value] : state.edits) {
        if (!radeon_field_in(part, field)) continue;
        out.push_back({field, value});
        if (const auto row = wanted.find(field); row != wanted.end()) row->second.current = value;
        curve = curve || od8::is_fan_curve(field);
    }
    const auto low = wanted.find(od8::core_min), high = wanted.find(od8::core_max);
    if (part == RadeonPart::clocks && low != wanted.end() && high != wanted.end() && low->second.current > high->second.current)
        wrong = "The minimum core clock is above the maximum";
    if (curve) wrong = radeon_fan_curve_error(wanted);
    return out;
}
SmuLimits radeon_clock_edit(const RadeonClockDraft& draft, const SmuRange& range) {
    SmuLimits out;
    const auto low = static_cast<uint32_t>(std::max(0LL, std::llround(draft.low))), high = static_cast<uint32_t>(std::max(0LL, std::llround(draft.high)));
    if (low != range.low) out.low = low;
    if (high != range.high) out.high = high;
    return out;
}
namespace {
float u(float value) { return value * ImGui::GetFontSize() / 18.0f; }
void note(const char* text, bool warning = false) {
    ImGui::PushStyleColor(ImGuiCol_Text, warning ? ImVec4(0.96f, 0.72f, 0.37f, 1) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}
void tip(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(u(360));
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}
std::string number(int value, const char* unit) { return std::to_string(value) + (*unit ? " " : "") + tr(unit); }
float button(const char* text) { return ImGui::CalcTextSize(text).x + 2 * ImGui::GetStyle().FramePadding.x; }

// A slider with its number beside it; the number alone where there is no room for both.
bool value_editor(double& value, double low, double high) {
    const float available = ImGui::GetContentRegionAvail().x, entry = u(74);
    bool changed = false;
    if (available > u(170)) {
        ImGui::SetNextItemWidth(available - entry - ImGui::GetStyle().ItemSpacing.x);
        changed = whole_number_slider("##slider", value, low, high, " ", ImGuiSliderFlags_NoInput);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(entry);
    } else ImGui::SetNextItemWidth(available);
    return whole_number_input("##value", value) || changed;
}
struct Row { int field; const char* name; const char* unit; const char* help; };
const Row clock_rows[] = {
    {od8::core_max, "Core clock maximum", "MHz", "The highest core clock that the card may ask for. Power, voltage and temperature can keep it lower."},
    {od8::core_min, "Core clock minimum", "MHz", "The lowest core clock under load."},
    {od8::memory_max, "Memory clock maximum", "MHz", "The real memory clock. GDDR6 moves eight bits per pin with each clock: 2500 MHz are 20 Gbps."},
    {od8::core_voltage, "Core voltage", "mV", "The voltage at the top of the curve. A lower one is an undervolt: it leaves more of the power limit for clocks, and too low a one crashes. AMD's driver ignores anything above the end of this range."},
    {od8::power_percent, "Power limit", "%", "How far the power limit is from the card's own. Voltage regulator below can go further."},
    {od8::tdc_percent, "Current limit (TDC)", "%", "How far the limit of the sustained core current is from the card's own."},
};
bool row_begin(const char* name, const char* help) {
    ImGui::TableNextRow(); ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(tr(name)); tip(tr(help));
    return ImGui::TableNextColumn();
}
// A wider page would only pull each name and its value apart.
ImVec2 table_width() { return {std::min(ImGui::GetContentRegionAvail().x, u(900)), 0}; }
bool table(const char* id, const char* reset) {
    if (!ImGui::BeginTable(id, 4, ImGuiTableFlags_SizingStretchProp, table_width())) return false;
    ImGui::TableSetupColumn(tr("Control"), ImGuiTableColumnFlags_WidthFixed, u(185));
    ImGui::TableSetupColumn(tr("Configured"), ImGuiTableColumnFlags_WidthFixed, u(95));
    ImGui::TableSetupColumn(tr("Draft"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Reset"), ImGuiTableColumnFlags_WidthFixed, button(tr(reset)));
    return true;
}
class Panel {
public:
    Panel(RadeonViewState& state, const RadeonViewContext& context, RadeonViewOutput& out)
        : state_(state), context_(context), out_(out),
          write_(context.data.tuning && context.unlocked && !context.busy) {}
    void clocks() {
        if (!notes()) return;
        if (table("radeon-clocks", "Default")) {
            for (const auto& row : clock_rows) value_row(row);
            ImGui::EndTable();
        }
        automatic_note();
        apply(RadeonPart::clocks);
    }
    void fan() {
        if (!notes()) return;
        const auto& settings = context_.data.settings;
        const bool curve = settings.count(od8::fan_curve) != 0;
        if (curve && ImGui::BeginTable("radeon-fan-curve", od8::fan_points + 1, ImGuiTableFlags_SizingStretchSame, table_width())) {
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, u(120));
            for (int line = 0; line < 2; ++line) {
                ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(line ? tr("Fan speed (%)") : tr("Temperature (C)"));
                for (int point = 0; point < od8::fan_points; ++point) {
                    const int field = od8::fan_curve + 2 * point + line;
                    const auto row = settings.find(field);
                    ImGui::TableNextColumn();
                    if (row == settings.end()) { ImGui::TextUnformatted("--"); continue; }
                    ImGui::PushID(field);
                    ImGui::BeginDisabled(!write_);
                    ImGui::SetNextItemWidth(-1);
                    double value = wanted(field);
                    // Typed digits pass through values below the range, so the range applies when the box is left.
                    if (whole_number_input("##point", value)) state_.edits[field] = static_cast<int>(value);
                    if (ImGui::IsItemDeactivatedAfterEdit()) edit_radeon(state_, context_.data, field, static_cast<int>(value));
                    ImGui::EndDisabled();
                    tip((number(row->second.low, "") + " - " + number(row->second.high, "")).c_str());
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
        if (table("radeon-fan-options", "Default")) {
            if (const auto row = settings.find(od8::zero_rpm); row != settings.end()) {
                row_begin("Zero RPM", "The fans stand still while the card is cool.");
                configured(row->second.current ? tr("On") : tr("Off"));
                bool on = wanted(od8::zero_rpm) != 0;
                ImGui::BeginDisabled(!write_);
                if (gate_switch("##zero-rpm", &on)) edit_radeon(state_, context_.data, od8::zero_rpm, on);
                ImGui::EndDisabled();
                ImGui::TableNextColumn(); reset_button({od8::zero_rpm});
            }
            value_row({od8::zero_rpm_stop, "Zero RPM below", "C", "The fans stop below this temperature."});
            ImGui::EndTable();
        }
        apply(RadeonPart::fan);
        if (curve) {
            std::vector<int> fields;
            for (int field = od8::fan_curve; field < od8::fan_curve + 2 * od8::fan_points; ++field) if (settings.count(field)) fields.push_back(field);
            same_line_button_if_fits(tr("Automatic fan curve"));
            reset_button(fields, "Automatic fan curve");
        }
    }
    void timings() {
        if (!notes()) return;
        if (!context_.data.settings.count(od8::memory_timing)) { note(tr("AMD's driver offers no memory timings for this card.")); return; }
        if (table("radeon-timings", "Default")) { timing_row(); ImGui::EndTable(); }
        apply(RadeonPart::timings);
        note(tr("The sets of memory timings in AMD's driver. The driver offers no single timings to set."));
    }
    void fabric() {
        const auto& data = context_.data;
        if (!data.clocks_offered) { note(tr("Druta knows these requests for RDNA 3 graphics cards (RX 7000) only.")); return; }
        if (!data.clocks_ready) {
            note(tr("AMD's driver has no setting for these two clocks. Druta can ask the card's power controller itself."));
            start(data.clocks_note);
            return;
        }
        for (size_t i = 0; i < data.clocks.size(); ++i) clock(i);
        if (!data.clocks_note.empty()) note(data.clocks_note.c_str(), true);
        note(tr("You can type a clock above the range, but the power controller decides: its highest clock is in a table that AMD signs. "
            "AMD's driver uses the same controller and can replace these limits. They end with a restart of the graphics driver."));
        if (!data.firmware.empty()) note((std::string(tr("Power controller firmware")) + " " + data.firmware).c_str());
    }
    void regulators() {
        const auto& data = context_.data;
        if (!data.clocks_offered) { note(tr("Druta knows the voltage regulators of RDNA 3 graphics cards (RX 7000) only.")); return; }
        if (!data.regulators_ready) {
            note(tr("Voltage offsets and a higher power limit, beyond what AMD's driver allows. They are set in the card's voltage regulator chips, "
                "not in the power table that AMD signs."));
            start(data.clocks_ready ? data.regulators_note : data.clocks_note);
            return;
        }
        const bool write = context_.unlocked && !context_.busy;
        if (table("radeon-regulators", "Default")) {
            if (const auto now = data.current_scale()) {
                row_begin("Power and current limit", "At 150 per cent the regulators report a third less current than there is, so a power limit of 300 W lets the card draw up to "
                    "about 450 W. 150 per cent is a common start.");
                configured(number(*now, "%"));
                double value = state_.current_scale.value_or(*now);
                ImGui::BeginDisabled(!write);
                if (value_editor(value, regulator_scale_low, regulator_scale_high)) state_.current_scale = static_cast<int>(std::lround(value));
                if (!ImGui::IsAnyItemActive() && state_.current_scale) edit_current_scale(state_, data, *state_.current_scale);
                ImGui::TableNextColumn();
                ImGui::BeginDisabled(*now == regulator_scale_low);
                if (ImGui::Button(tr("Default"))) { RadeonRequest request; request.current_scale = regulator_scale_low; state_.current_scale.reset(); regulate(std::move(request)); }
                ImGui::EndDisabled(); ImGui::EndDisabled();
            }
            for (const Rail rail : radeon_rails) rail_row(rail, write);
            ImGui::EndTable();
        }
        // A number that is still being typed counts as the nearest one that the regulator takes.
        RadeonViewState typed = state_;
        if (typed.current_scale) edit_current_scale(typed, data, *typed.current_scale);
        for (const auto& [rail, millivolts] : state_.offsets) edit_rail_offset(typed, data, rail, millivolts);
        RadeonRequest request;
        request.current_scale = typed.current_scale;
        for (const auto& edit : typed.offsets) request.offsets.push_back(edit);
        const bool nothing = !request.current_scale && request.offsets.empty();
        ImGui::BeginDisabled(!write || nothing);
        if (primary_button(tr("Apply changes"))) regulate(std::move(request));
        ImGui::EndDisabled();
        same_line_button_if_fits(tr("Discard changes"));
        ImGui::BeginDisabled(nothing);
        if (ImGui::Button(tr("Discard changes"))) { state_.offsets.clear(); state_.current_scale.reset(); }
        ImGui::EndDisabled();
        if (!data.regulators_note.empty()) note(data.regulators_note.c_str(), true);
        note(tr("Too much voltage or power can destroy the card. Above 100 per cent the power readings are too low by the same factor."), true);
        if (const auto stored = data.stored_scale(); stored && *stored != regulator_scale_low)
            note((std::string(tr("The chips have this power and current limit in their own storage, saved there by another program")) + ": " + number(*stored, "%")).c_str(), true);
        note(tr("An offset is added to the voltage that the card asks for. What Druta sets stays after a restart of Windows. After the PC was off and without power, "
            "the chips have their stored values again."));
        if (!data.regulator_chips.empty()) note((std::string(tr("Voltage regulators")) + ": " + data.regulator_chips).c_str());
    }
private:
    RadeonViewState& state_;
    const RadeonViewContext& context_;
    RadeonViewOutput& out_;
    bool write_;

    // The switch at the top starts the register driver; a start that failed can be tried again here.
    void start(const std::string& failed) {
        if (!context_.data.clocks_ready) {
            note(tr("Turn on Direct access at the top of the window for this."));
        }
        if (!context_.administrator) note(tr("Restart Druta as administrator first."), true);
        if (failed.empty()) return;
        note(failed.c_str(), true);
        ImGui::BeginDisabled(!context_.administrator || !context_.unlocked || context_.busy);
        if (ImGui::Button(tr("Try again"))) queue(Command::Operation::radeon_clock_start, std::make_shared<RadeonRequest>());
        ImGui::EndDisabled();
    }
    void rail_row(Rail rail, bool write) {
        const auto& row = context_.data.rails[static_cast<size_t>(rail)];
        if (!row.offset) return;
        const auto signed_number = [](int value) { return (value > 0 ? "+" : "") + std::to_string(value) + " mV"; };
        const char* help = rail == Rail::core ? "The core voltage." : rail == Rail::soc ? "The voltage of the SoC part: fabric, display and memory controller logic."
            : rail == Rail::usr ? "The USR rail of the regulator. Its use on the card is not documented." : rail == Rail::memory ? "The voltage of the memory chips."
            : "The voltage of the memory interface in the GPU.";
        const auto range = rail_offset_range(rail);
        ImGui::PushID(static_cast<int>(rail));
        row_begin((std::string(rail_name(rail)) + " " + tr("offset")).c_str(), help);
        configured(signed_number(*row.offset));
        const auto edit = state_.offsets.find(rail);
        double value = edit == state_.offsets.end() ? *row.offset : edit->second;
        ImGui::BeginDisabled(!write);
        ImGui::BeginGroup();
        if (value_editor(value, range.low, range.high)) state_.offsets[rail] = static_cast<int>(std::lround(value));
        ImGui::EndGroup();
        if (!ImGui::IsItemActive()) if (const auto at = state_.offsets.find(rail); at != state_.offsets.end()) edit_rail_offset(state_, context_.data, rail, at->second);
        tip((signed_number(range.low) + " - " + signed_number(range.high)).c_str());
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(*row.offset == 0);
        if (ImGui::Button(tr("Default"))) { RadeonRequest request; request.offsets = {{rail, 0}}; state_.offsets.erase(rail); regulate(std::move(request)); }
        ImGui::EndDisabled(); ImGui::EndDisabled();
        ImGui::PopID();
    }
    void regulate(RadeonRequest request) { queue(Command::Operation::radeon_regulator, std::make_shared<RadeonRequest>(std::move(request))); }
    int wanted(int field) const {
        const auto edit = state_.edits.find(field);
        return edit != state_.edits.end() ? edit->second : context_.data.settings.at(field).current;
    }
    bool notes() const {
        const auto& data = context_.data;
        if (!data.note.empty()) note(data.stale ? (std::string(tr("The settings could not be read again; these are the last ones.")) + " " + data.note).c_str()
            : tr(data.note.c_str()), data.stale);
        if (data.settings.empty() && data.note.empty()) note(tr("Reading the settings of this card..."));
        return !data.settings.empty();
    }
    void automatic_note() const {
        for (const int field : {16, 17, 18}) // Adrenalin's automatic undervolt, core overclock and memory overclock
            if (const auto row = context_.data.settings.find(field); row != context_.data.settings.end() && row->second.current) {
                note(tr("Automatic tuning is on in AMD's software. It can replace the values above."), true); return;
            }
    }
    static void configured(const std::string& text) {
        ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(text.c_str()); ImGui::TableNextColumn();
    }
    void reset_button(const std::vector<int>& fields, const char* text = "Default") {
        const bool there = std::all_of(fields.begin(), fields.end(), [&](int field) {
            const auto& row = context_.data.settings.at(field); return row.current == row.stock; });
        ImGui::BeginDisabled(!write_ || there);
        ImGui::PushID(fields[0]);
        if (ImGui::Button(tr(text))) {
            std::vector<RadeonChange> changes;
            for (const int field : fields) { changes.push_back({field, {}}); state_.edits.erase(field); }
            send(std::move(changes));
        }
        ImGui::PopID();
        ImGui::EndDisabled();
        if (fields.size() == 1) {
            const auto& row = context_.data.settings.at(fields[0]);
            tip((std::string(tr("Default")) + ": " + std::to_string(row.stock)).c_str());
        }
    }
    void value_row(const Row& row) {
        const auto found = context_.data.settings.find(row.field);
        if (found == context_.data.settings.end()) return;
        const auto& setting = found->second;
        ImGui::PushID(row.field);
        row_begin(row.name, row.help);
        configured(number(setting.current, row.unit));
        ImGui::BeginDisabled(!write_);
        ImGui::BeginGroup();
        double value = wanted(row.field);
        if (value_editor(value, setting.low, setting.high)) state_.edits[row.field] = static_cast<int>(std::lround(value));
        ImGui::EndGroup();
        if (ImGui::IsItemDeactivatedAfterEdit() || !ImGui::IsItemActive())
            if (const auto edit = state_.edits.find(row.field); edit != state_.edits.end()) edit_radeon(state_, context_.data, row.field, edit->second);
        ImGui::EndDisabled();
        tip((number(setting.low, row.unit) + " - " + number(setting.high, row.unit)).c_str());
        ImGui::TableNextColumn(); reset_button({row.field});
        ImGui::PopID();
    }
    void timing_row() {
        const auto found = context_.data.settings.find(od8::memory_timing);
        if (found == context_.data.settings.end()) return;
        const auto name = [](int level) -> std::string {
            return level == 0 ? tr("Default") : level == 1 ? tr("Fast timing") : std::string(tr("Level")) + " " + std::to_string(level); };
        row_begin("Timing set", "The sets of memory timings in AMD's driver. The driver offers no single timings to set.");
        configured(name(found->second.current));
        ImGui::BeginDisabled(!write_);
        ImGui::SetNextItemWidth(-1);
        const int now = wanted(od8::memory_timing);
        if (ImGui::BeginCombo("##memory-timing", name(now).c_str())) {
            for (int level = found->second.low; level <= found->second.high; ++level)
                if (ImGui::Selectable(name(level).c_str(), level == now)) edit_radeon(state_, context_.data, od8::memory_timing, level);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::TableNextColumn(); reset_button({od8::memory_timing});
    }
    void apply(RadeonPart part) {
        std::string wrong;
        auto changes = radeon_edits(state_, context_.data, part, wrong);
        if (!wrong.empty()) note(tr(wrong.c_str()), true);
        ImGui::BeginDisabled(!write_ || changes.empty() || !wrong.empty());
        if (primary_button(tr("Apply changes"))) send(std::move(changes));
        ImGui::EndDisabled();
        same_line_button_if_fits(tr("Discard changes"));
        ImGui::BeginDisabled(changes.empty() && wrong.empty());
        if (ImGui::Button(tr("Discard changes")))
            for (auto edit = state_.edits.begin(); edit != state_.edits.end();)
                edit = radeon_field_in(part, edit->first) ? state_.edits.erase(edit) : std::next(edit);
        ImGui::EndDisabled();
    }
    void clock(size_t index) {
        const auto& clock = context_.data.clocks[index];
        if (!clock.range) return;
        auto& draft = state_.clocks[index];
        ImGui::PushID(static_cast<int>(index));
        ImGui::SeparatorText(smu_clock_name(clock.clock));
        const auto side = [](const std::optional<uint32_t>& v) { return v ? std::to_string(*v) + " MHz" : std::string(tr("automatic")); };
        ImGui::TextWrapped("%s: %u - %u MHz. %s: %s", tr("Range of this card"), clock.range->low, clock.range->high, tr("Asked for"),
            clock.requested ? (std::string(tr("minimum")) + " " + side(clock.requested->low) + ", " + tr("maximum") + " " + side(clock.requested->high)).c_str()
                : tr("nothing by Druta yet"));
        const auto& sensors = context_.data.sensors;
        if (const auto now = sensors.find(clock.clock == SmuClock::soc ? pmlog::soc_clock : pmlog::fabric_clock); now != sensors.end()) ImGui::TextWrapped("%s: %d MHz", tr("Runs now at"), now->second);
        if (clock.took) ImGui::TextWrapped("%s: %u - %u MHz", tr("The card took"), clock.took->low, clock.took->high);
        ImGui::BeginDisabled(!context_.unlocked || context_.busy);
        if (ImGui::BeginTable("limits", 2, ImGuiTableFlags_SizingStretchProp, table_width())) {
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, u(120));
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
            for (const bool high : {false, true}) {
                ImGui::PushID(high);
                ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(high ? tr("Maximum") : tr("Minimum"));
                ImGui::TableNextColumn();
                if (value_editor(high ? draft.high : draft.low, clock.range->low, clock.range->high)) draft.edited = true;
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        const auto outside = [&](double v) { return v < clock.range->low || v >= 0xFFFE; };
        const bool wrong = outside(draft.low) || outside(draft.high) || draft.low > draft.high;
        ImGui::BeginDisabled(!draft.edited || wrong);
        if (primary_button(tr("Apply limits"))) limit(clock.clock, radeon_clock_edit(draft, *clock.range));
        ImGui::EndDisabled();
        if (draft.edited && wrong) tip(tr("The minimum cannot be below the range of this card or above the maximum."));
        same_line_button_if_fits(tr("Automatic"));
        if (ImGui::Button(tr("Automatic"))) { draft.edited = false; limit(clock.clock, {}); }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    void send(std::vector<RadeonChange> changes) {
        auto request = std::make_shared<RadeonRequest>();
        request->changes = std::move(changes);
        queue(Command::Operation::radeon_apply, std::move(request));
    }
    void limit(SmuClock clock, const SmuLimits& limits) {
        auto request = std::make_shared<RadeonRequest>();
        request->clock = clock; request->limits = limits;
        queue(Command::Operation::radeon_clock_limits, std::move(request));
    }
    void queue(Command::Operation operation, std::shared_ptr<const RadeonRequest> request) {
        Command command;
        command.operation = operation; command.radeon = std::move(request);
        out_.commands.push_back(std::move(command));
    }
};
}
void draw_radeon_part(RadeonViewState& state, const RadeonViewContext& context, RadeonPart part, RadeonViewOutput& out) {
    ImGui::PushID("radeon"); ImGui::PushID(static_cast<int>(part));
    Panel panel(state, context, out);
    if (part == RadeonPart::clocks) panel.clocks();
    else if (part == RadeonPart::fan) panel.fan();
    else if (part == RadeonPart::timings) panel.timings();
    else if (part == RadeonPart::regulators) panel.regulators();
    else panel.fabric();
    ImGui::PopID(); ImGui::PopID();
}
}
