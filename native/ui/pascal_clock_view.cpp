// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pascal_clock_view.h"
#include "translations.h"
#include "clock_recovery_boot_bcd.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

namespace druta::ui {

namespace {
const char* domain_name(PascalClockDomain domain, bool state_targets) {
    switch (domain) {
        case PascalClockDomain::gpc: return "GPC";
        case PascalClockDomain::tfaw: return "tFAW";
        case PascalClockDomain::xbar: return "XBAR";
        case PascalClockDomain::sys: return state_targets ? "SYS" : tr("SYS / Video");
        case PascalClockDomain::l2: return "L2";
        case PascalClockDomain::hub: return "HUB";
        case PascalClockDomain::video: return "VIDEO";
        case PascalClockDomain::pwr: return "PWR";
        case PascalClockDomain::display: return "DISP";
        case PascalClockDomain::memory: return "MEM";
        case PascalClockDomain::core: return "CORE";
        case PascalClockDomain::shader: return "SHADER";
        case PascalClockDomain::host: return "HOST";
        case PascalClockDomain::leg: return "LEG";
        case PascalClockDomain::vps: return "VPS";
        case PascalClockDomain::gpu_cache: return "GPU CACHE";
        case PascalClockDomain::volt_rel: return "REL";
        case PascalClockDomain::volt_alt: return "ALT";
        case PascalClockDomain::volt_ov: return "OV";
        case PascalClockDomain::volt_min: return "VMIN";
        case PascalClockDomain::mem_wr: return "tWR";
        case PascalClockDomain::mem_wtr: return "tWTR";
        case PascalClockDomain::mem_cl: return "CL";
        case PascalClockDomain::mem_rc: return "tRC";
        case PascalClockDomain::mem_rfc: return "tRFC";
        case PascalClockDomain::mem_ras: return "tRAS";
        case PascalClockDomain::mem_rp: return "tRP";
        case PascalClockDomain::mem_rcdrd: return "tRCDRD";
        case PascalClockDomain::mem_rcdwr: return "tRCDWR";
        case PascalClockDomain::mem_rrd: return "tRRD";
        default: return "";
    }
}

std::string field_name(PascalClockDomain domain, PascalClockKind kind, bool state_targets) {
    if (firmware_group(domain) == FirmwareGroup::power || domain == PascalClockDomain::volt_step)
        return kind == PascalClockKind::minimum ? tr("Minimum") : kind == PascalClockKind::maximum ? tr("Maximum") : tr("Rated");
    std::string name = domain_name(domain, state_targets);
    if (kind == PascalClockKind::minimum) name += std::string(" ") + tr("min");
    if (kind == PascalClockKind::maximum) name += std::string(" ") + tr("max");
    return name;
}

std::string state_name(int pstate) {
    return pstate == -1 ? tr("All states") : "P" + std::to_string(pstate);
}

const char* limit_unit(PascalClockDomain domain) {
    return domain == PascalClockDomain::power_limit ? "W" : domain == PascalClockDomain::current_limit ? "A" : "mV";
}

std::string limit_name(const PascalClockTable& table, int row) {
    for (const auto& field : table.fields)
        if (field.pstate == row && field.board && firmware_group(field.domain) == FirmwareGroup::power) return tr("Board power");
    char text[96];
    std::snprintf(text, sizeof text, tr("Limit %d"), row);
    return text;
}

std::string states_name(const PascalClockField& field) {
    std::string name;
    for (int state = 0; state < 16; ++state)
        if (field.states & (1u << state)) name += (name.empty() ? "" : ", ") + state_name(state);
    return name;
}

// The name of one row: "P0, P2 min" for a voltage that two states share, "P0" for one that has no range.
std::string row_name(const PascalClockField& field, bool state_targets) {
    if (field.domain != PascalClockDomain::volt_state) return field_name(field.domain, field.kind, state_targets);
    if (field.kind == PascalClockKind::state) return states_name(field);
    return states_name(field) + " " + (field.kind == PascalClockKind::minimum ? tr("min") : tr("max"));
}

// "Row 3 (P0)" of the memory timing table.
std::string timing_row_name(const PascalClockField& field) {
    char text[96];
    std::snprintf(text, sizeof text, tr("Row %d (%s)"), field.pstate, states_name(field).c_str());
    return text;
}

bool milli_unit(PascalClockDomain domain) {
    const auto group = firmware_group(domain);
    return group == FirmwareGroup::power || group == FirmwareGroup::voltage;
}

// "CLK 36: 954.0 MHz", or the lowest and highest clock of a voltage that several steps share.
std::string step_name(const PascalClockField& field) {
    char text[64];
    if (field.clock == field.clock_top) std::snprintf(text, sizeof text, "CLK %d: %.1f MHz", field.pstate, field.clock * 0.5);
    else std::snprintf(text, sizeof text, "CLK %d: %.1f - %.1f MHz", field.pstate, field.clock * 0.5, field.clock_top * 0.5);
    return text;
}

template<class Rows, class Field>
auto matching_row(Rows& rows, const Field& field) {
    return std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return same_pascal_clock(row, field); });
}

bool writable(const PascalClockField& field) {
    return field.minimum < field.maximum && field.current >= field.minimum && field.current <= field.maximum;
}
}

bool has_writable_pascal_clock(const PascalClockTable* table, PascalClockDomain domain) {
    return table && table->ok && std::any_of(table->fields.begin(), table->fields.end(), [&](const auto& field) {
        return field.domain == domain && writable(field);
    });
}

bool has_firmware_group(const PascalClockTable* table, FirmwareGroup group) {
    return table && table->ok && std::any_of(table->fields.begin(), table->fields.end(), [&](const auto& field) {
        return firmware_group(field.domain) == group && writable(field);
    });
}

double pascal_clock_display_value(const PascalClockField& field, int raw) {
    if (milli_unit(field.domain)) return raw / 1000.0;
    return pascal_clock_percent(field.pstate, field.kind) || !pascal_clock_doubled(field.domain) ? raw : raw * 0.5;
}

int pascal_clock_raw_value(const PascalClockField& field, double displayed) {
    if (!writable(field) || !std::isfinite(displayed)) return field.current;
    const double raw = displayed / pascal_clock_display_value(field, 1);
    return static_cast<int>(std::lround(std::clamp(raw, double(field.minimum), double(field.maximum))));
}

void PascalClockViewState::sync(uint64_t next_generation) {
    if (generation != next_generation) {
        *this = {};
        generation = next_generation;
    }
}

void PascalClockViewState::stage(const PascalClockField& field, int raw_value) {
    if (!writable(field) || raw_value < field.minimum || raw_value > field.maximum) return;
    if (!field.choices.empty() && std::find(field.choices.begin(), field.choices.end(), raw_value) == field.choices.end()) return;
    auto it = matching_row(drafts, field);
    if (it != drafts.end() && it->expected != field.current) return;
    if (raw_value == (it == drafts.end() ? field.current : it->value)) return;
    if (raw_value == field.current) {
        if (it != drafts.end()) drafts.erase(it);
    } else if (it == drafts.end()) {
        drafts.push_back({field.domain, field.pstate, field.current, raw_value, {}, field.kind});
    } else {
        it->value = raw_value;
    }
    reviewing = false;
    arm_safe_mode = false;
}

void PascalClockViewState::discard() {
    drafts.clear();
    reviewing = false;
    arm_safe_mode = false;
}

bool PascalClockViewState::has_ratio_edit(const PascalClockTable* table) const {
    const bool maxima = table && !table->state_targets;
    return std::any_of(drafts.begin(), drafts.end(), [&](const PascalClockEdit& edit) {
        return edit.pstate == -1 && (edit.kind == PascalClockKind::state || (maxima && edit.kind == PascalClockKind::maximum)) && edit.value != edit.expected &&
               (edit.domain == PascalClockDomain::xbar || edit.domain == PascalClockDomain::sys);
    });
}

bool PascalClockViewState::current(const PascalClockTable* table) const {
    if (!table || !table->ok || drafts.empty()) return false;
    for (const auto& draft : drafts) {
        const auto it = matching_row(table->fields, draft);
        if (it == table->fields.end() || !writable(*it) || it->current != draft.expected ||
            draft.value < it->minimum || draft.value > it->maximum) return false;
    }
    return !pascal_clock_conflict(table->fields, drafts);
}

PascalClockApply PascalClockViewState::confirm(const PascalClockTable* table, bool enabled) {
    if (!enabled || !reviewing || !current(table)) {
        reviewing = false;
        return {};
    }
    const bool arm = arm_safe_mode && has_ratio_edit(table);
    // The drafts stay until the clocks read back: a success restarts Druta, and a refused Apply is sent again from them.
    reviewing = arm_safe_mode = false;
    return {drafts, arm};
}

namespace {
void draw_field(PascalClockViewState& view, const PascalClockTable& table, const PascalClockField& field,
                bool editable, const std::optional<PascalClockReference>& reference, bool compact_ratio) {
    const bool ratio = pascal_clock_percent(field.pstate, field.kind);
    const auto draft = matching_row(view.drafts, field);
    const bool stale = draft != view.drafts.end() && draft->expected != field.current;
    int value = draft == view.drafts.end() ? field.current : draft->value;
    ImGui::PushID(field.pstate);
    ImGui::PushID(static_cast<int>(field.domain) + 64 * static_cast<int>(field.kind));
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted((field.pstate == -1 && !table.state_targets ? std::string(domain_name(field.domain, false)) :
                            row_name(field, table.state_targets)).c_str());
    ImGui::TableSetColumnIndex(1);
    ImGui::BeginDisabled(!editable || stale);
    ImGui::SetNextItemWidth(-1);
    if (!field.choices.empty()) {
        const auto text = [&](int raw) {
            char number[32];
            std::snprintf(number, sizeof number, milli_unit(field.domain) ? "%.2f" : "%.0f", pascal_clock_display_value(field, raw));
            return std::string(number);
        };
        if (ImGui::BeginCombo("##choice", text(value).c_str())) {
            for (const int choice : field.choices) {
                if (ImGui::Selectable(text(choice).c_str(), choice == value)) view.stage(field, choice);
                if (choice == value) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::PopID();
        ImGui::PopID();
        return;
    }
    if (ImGui::SliderInt("##slider", &value, field.minimum, field.maximum, " ", ImGuiSliderFlags_NoInput)) {
        value = std::clamp((value + field.step / 2) / field.step * field.step, field.minimum, field.maximum);
        view.stage(field, value);
    }
    ImGui::TableSetColumnIndex(2);
    double number = pascal_clock_display_value(field, value);
    const double step = pascal_clock_display_value(field, field.step);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputDouble("##value", &number, step, 0.0,
                           ratio || firmware_group(field.domain) == FirmwareGroup::timings ? "%.0f" :
                               firmware_group(field.domain) == FirmwareGroup::voltage ? "%.2f" : "%.1f",
                           ImGuiInputTextFlags_EnterReturnsTrue) && std::isfinite(number)) {
        view.stage(field, pascal_clock_raw_value(field, number));
    }
    ImGui::EndDisabled();
    if (ratio && !table.state_targets) {
        if (!compact_ratio) {
            ImGui::TableSetColumnIndex(3);
            ImGui::AlignTextToFramePadding();
        }
        const auto preview = pascal_clock_preview(table, view.drafts, field.domain, 0,
            reference ? std::optional<double>(reference->peak_mhz) : std::nullopt);
        if (preview.nominal_mhz) ImGui::Text(compact_ratio ? "~%.1f MHz" : "%.1f MHz", *preview.nominal_mhz);
        else ImGui::TextDisabled("--");
    }
    ImGui::PopID();
    ImGui::PopID();
}

// The selector uses just the rows decoded on this adapter. P0 sorts first even
// when the firmware lists its low-power states before the performance state.
void draw_controls(PascalClockViewState& state, const PascalClockTable& table, bool editable,
                   const std::optional<PascalClockReference>& reference) {
    std::vector<int> states;
    bool ratios = false, shared_limits = false;
    for (const auto& field : table.fields) {
        if (!writable(field) || firmware_group(field.domain) != FirmwareGroup::clocks) continue;
        if (field.pstate == -1) (table.state_targets || field.kind == PascalClockKind::maximum ? shared_limits : ratios) = true;
        else if (std::find(states.begin(), states.end(), field.pstate) == states.end())
            states.push_back(field.pstate);
    }
    std::sort(states.begin(), states.end());
    const auto& style = ImGui::GetStyle();
    float digit_width = 0;
    for (char digit = '0'; digit <= '9'; ++digit) {
        const char text[] = {digit, '\0'};
        digit_width = std::max(digit_width, ImGui::CalcTextSize(text).x);
    }
    // InputDouble takes the frame padding, two square buttons and two gaps out of the column.
    const float frame_height = ImGui::GetFrameHeight();
    const float input_chrome = 2 * (style.FramePadding.x + frame_height + style.ItemInnerSpacing.x);
    float label_width = 0;
    for (const auto& field : table.fields) if (firmware_group(field.domain) == FirmwareGroup::clocks)
        label_width = std::max(label_width, ImGui::CalcTextSize(field_name(field.domain, field.kind, table.state_targets).c_str()).x);
    const float target_width = ImGui::CalcTextSize("9999.9 MHz").x;
    enum class Group { states, limits, ratios };
    auto draw_group = [&](int pstate, Group group) {
        const bool ratio = group == Group::ratios;
        const auto shown = [&](const PascalClockField& field) {
            const bool percent = pascal_clock_percent(field.pstate, field.kind);
            return firmware_group(field.domain) == FirmwareGroup::clocks &&
                field.pstate == pstate && writable(field) && percent == ratio &&
                (ratio || (field.kind != PascalClockKind::state) == (group == Group::limits));
        };
        if (std::none_of(table.fields.begin(), table.fields.end(), shown)) return;
        const float number_width = ratio ? 3 * digit_width : 5 * digit_width + ImGui::CalcTextSize(".").x;
        const float input_width = std::ceil(number_width + input_chrome) + 1;
        const bool estimates = ratio && !table.state_targets;
        const bool compact_ratio = estimates && ImGui::GetContentRegionAvail().x <
            label_width + input_width + target_width + 8 * style.CellPadding.x + 3 * frame_height;
        const bool target_column = estimates && !compact_ratio;
        const char* title = estimates ? tr("GPC ratio") : ratio ? tr("Boost ratio to GPC") : group == Group::limits ? table.state_targets ? tr("Boost limit") : tr("Maximum") :
            table.state_targets ? tr("Nominal target") : tr("Maximum");
        if (ImGui::BeginTable(ratio ? "shared_ratios" : group == Group::limits ? "boost_limits" : "state_ceilings", target_column ? 4 : 3,
                              ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(tr("Clock"), ImGuiTableColumnFlags_WidthFixed, label_width);
            ImGui::TableSetupColumn(title, ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn(ratio ? "%" : "MHz", ImGuiTableColumnFlags_WidthFixed,
                                    compact_ratio ? std::max(input_width, ImGui::CalcTextSize("~9999.9 MHz").x) : input_width);
            if (target_column) ImGui::TableSetupColumn(tr("Est. target"), ImGuiTableColumnFlags_WidthFixed, target_width);
            ImGui::TableHeadersRow();
            for (const auto& field : table.fields)
                if (shown(field))
                    draw_field(state, table, field, editable, reference, compact_ratio);
            ImGui::EndTable();
        }
    };
    if (!states.empty()) {
        if (std::find(states.begin(), states.end(), state.selected_pstate) == states.end())
            state.selected_pstate = states.front();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
        if (ImGui::BeginCombo(tr_label("Performance state"), state_name(state.selected_pstate).c_str())) {
            for (int pstate : states) {
                const bool selected = pstate == state.selected_pstate;
                if (ImGui::Selectable(state_name(pstate).c_str(), selected)) state.selected_pstate = pstate;
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        draw_group(state.selected_pstate, Group::states);
        if (table.state_targets) {
            draw_group(state.selected_pstate, Group::limits);
            draw_group(state.selected_pstate, Group::ratios);
        }
    }
    if (shared_limits) {
        ImGui::TextUnformatted(table.state_targets ? tr("All states") : tr("XBAR and SYS maximum (all states)"));
        ImGui::PushID("all");
        draw_group(-1, Group::limits);
        ImGui::PopID();
    }
    if (ratios) {
        ImGui::TextUnformatted(tr("GPC clock ratios (all states)"));
        draw_group(-1, Group::ratios);
        if (reference)
            ImGui::TextWrapped(tr("%sP0 V/F peak is %.1f MHz at %.2f mV (NVVDD limit %.2f mV)."),
                reference->staged ? tr("Staged ") : "", reference->peak_mhz, reference->point_mv, reference->ceiling_mv);
        else
            ImGui::TextWrapped(tr("P0 estimate needs a current V/F curve and NVVDD limit."));
        for (const auto domain : {PascalClockDomain::xbar, PascalClockDomain::sys})
            if (const auto hold = pascal_clock_hold(table, state.drafts, domain, reference ? std::optional<double>(reference->peak_mhz) : std::nullopt))
                ImGui::TextWrapped(hold->all_states ? tr("%s should stop at %.1f MHz: raise its maximum for all states.") :
                                   tr("%s should stop at %.1f MHz: raise its P0 maximum."), domain_name(domain, false), hold->mhz);
    }
}
}

namespace {
template<class Shown>
void draw_limit_table(PascalClockViewState& state, const PascalClockTable& table, bool editable, const char* title,
                      const char* unit, const Shown& shown) {
    if (std::none_of(table.fields.begin(), table.fields.end(), shown)) return;
    float label = 0;
    for (const auto& field : table.fields)
        if (shown(field)) label = std::max(label, ImGui::CalcTextSize(row_name(field, true).c_str()).x);
    const auto& style = ImGui::GetStyle();
    const float input = std::ceil(ImGui::CalcTextSize("9999.99").x +
        2 * (style.FramePadding.x + ImGui::GetFrameHeight() + style.ItemInnerSpacing.x)) + 1;
    if (!ImGui::BeginTable(title, 3, ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthFixed, label);
    ImGui::TableSetupColumn(title, ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn(unit, ImGuiTableColumnFlags_WidthFixed, input);
    ImGui::TableHeadersRow();
    for (const auto& field : table.fields)
        if (shown(field)) draw_field(state, table, field, editable, {}, false);
    ImGui::EndTable();
}

void draw_power_limits(PascalClockViewState& state, const PascalClockTable& table, bool editable) {
    std::vector<int> rows;
    int board = -1;
    for (const auto& field : table.fields) {
        if (firmware_group(field.domain) != FirmwareGroup::power || !writable(field)) continue;
        if (std::find(rows.begin(), rows.end(), field.pstate) == rows.end()) rows.push_back(field.pstate);
        if (field.board) board = field.pstate;
    }
    if (std::find(rows.begin(), rows.end(), state.selected_limit) == rows.end())
        state.selected_limit = board >= 0 ? board : rows.front();
    // Nothing in the table names the other rows, so each shows its rated value beside its number.
    const auto caption = [&](int row) {
        std::string text = limit_name(table, row);
        for (const auto& field : table.fields) {
            if (field.pstate != row || field.kind != PascalClockKind::state ||
                firmware_group(field.domain) != FirmwareGroup::power) continue;
            char value[48];
            std::snprintf(value, sizeof value, " (%.1f %s)", field.current / 1000.0, limit_unit(field.domain));
            text += value;
        }
        return text;
    };
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo(tr_label("Power or current limit"), caption(state.selected_limit).c_str())) {
        for (int row : rows) {
            const bool selected = row == state.selected_limit;
            if (ImGui::Selectable(caption(row).c_str(), selected)) state.selected_limit = row;
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    const char* unit = "W";
    for (const auto& field : table.fields)
        if (field.pstate == state.selected_limit && field.domain == PascalClockDomain::current_limit) unit = "A";
    draw_limit_table(state, table, editable, tr("BIOS limit"), unit, [&](const PascalClockField& field) {
        return firmware_group(field.domain) == FirmwareGroup::power && field.pstate == state.selected_limit && writable(field);
    });
}

void draw_state_voltages(PascalClockViewState& state, const PascalClockTable& table, bool editable) {
    const auto shown = [](const PascalClockField& field) { return field.domain == PascalClockDomain::volt_state && writable(field); };
    if (std::none_of(table.fields.begin(), table.fields.end(), shown)) return;
    ImGui::Spacing();
    draw_limit_table(state, table, editable, tr("Voltage of the performance states"), "mV", shown);
    // The sum of the row and its linked rows, with the drafts in it.
    for (const auto& low : table.fields) {
        if (!shown(low) || low.kind != PascalClockKind::minimum) continue;
        auto high = low;
        high.kind = PascalClockKind::maximum;
        const auto top = matching_row(table.fields, high);
        if (top == table.fields.end()) continue;
        const auto total = [&](const PascalClockField& field, int added) {
            const auto draft = matching_row(state.drafts, field);
            return ((draft == state.drafts.end() ? field.current : draft->value) + added) / 1000.0;
        };
        ImGui::TextWrapped(tr("P%d total with the BIOS correction: %.2f to %.2f mV"), low.pstate,
                           total(low, low.added_low), total(*top, top->added_high));
    }
    if (std::any_of(table.fields.begin(), table.fields.end(), [&](const auto& field) { return shown(field) && field.kind == PascalClockKind::state; })) {
        ImGui::TextWrapped("%s", tr("The list holds the voltages in this BIOS. The driver uses the next higher one if a state asks for another "
                                    "value, and never more than the highest. For more, use the I2C regulator section if it finds the chip."));
        return;
    }
    ImGui::TextWrapped("%s", tr("Raise the minimum and the maximum to ask for more voltage in that state. "
                                "The driver should use it only if it is above the voltage of the clock step."));
}

void draw_memory_timings(PascalClockViewState& state, const PascalClockTable& table, bool editable) {
    std::vector<const PascalClockField*> rows;
    for (const auto& field : table.fields)
        if (firmware_group(field.domain) == FirmwareGroup::timings && writable(field) &&
            std::none_of(rows.begin(), rows.end(), [&](const auto* row) { return row->pstate == field.pstate; })) rows.push_back(&field);
    if (rows.empty()) return;
    std::stable_sort(rows.begin(), rows.end(), [](const auto* a, const auto* b) { return (a->states & 1) > (b->states & 1); });
    auto selected = std::find_if(rows.begin(), rows.end(), [&](const auto* row) { return row->pstate == state.selected_timing; });
    if (selected == rows.end()) selected = rows.begin();
    state.selected_timing = (*selected)->pstate;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo(tr_label("Timing row"), timing_row_name(**selected).c_str())) {
        for (const auto* row : rows) {
            const bool current = row->pstate == state.selected_timing;
            if (ImGui::Selectable(timing_row_name(*row).c_str(), current)) state.selected_timing = row->pstate;
            if (current) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    draw_limit_table(state, table, editable, tr("Memory timing"), tr("Cycles"), [&](const PascalClockField& field) {
        return firmware_group(field.domain) == FirmwareGroup::timings && field.pstate == state.selected_timing && writable(field);
    });
    ImGui::TextWrapped("%s", tr("The BIOS has one row for each kind of memory chip. The card uses the row that matches the timings on the Timings page in P0. "
                                "Lower values are faster. CL and tWR also go into the memory chips, so only values from this BIOS are offered."));
}

void draw_step_voltages(PascalClockViewState& state, const PascalClockTable& table, bool editable) {
    std::vector<const PascalClockField*> steps;
    int top = 0;  // the highest P0 clock of this BIOS
    for (const auto& field : table.fields) {
        if (field.domain == PascalClockDomain::gpc && field.pstate == 0 && field.kind != PascalClockKind::ratio)
            top = std::max(top, field.current);
        if (field.domain == PascalClockDomain::volt_step && writable(field) &&
            (steps.empty() || steps.back()->pstate != field.pstate)) steps.push_back(&field);
    }
    if (steps.empty()) return;
    const auto find = [&](int step) {
        return std::find_if(steps.begin(), steps.end(), [&](const auto* field) { return field->pstate == step; });
    };
    if (find(state.selected_step) == steps.end()) {
        const auto* best = steps.front();
        for (const auto* field : steps)
            if (field->clock_top <= top && field->clock_top >= best->clock_top) best = field;
        state.selected_step = best->pstate;
    }
    // Each step shows the range that the BIOS holds now, so the running voltage can be found in the list.
    const auto caption = [&](const PascalClockField& step) {
        double low = 0, high = 0;
        for (const auto& field : table.fields) {
            if (field.domain != step.domain || field.pstate != step.pstate) continue;
            (field.kind == PascalClockKind::minimum ? low : high) = field.current / 1000.0;
        }
        char range[48];
        std::snprintf(range, sizeof range, " (%.1f - %.1f mV)", low, high);
        return step_name(step) + range;
    };
    ImGui::Spacing();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20);
    if (ImGui::BeginCombo(tr_label("Clock step"), caption(**find(state.selected_step)).c_str(), ImGuiComboFlags_HeightLarge)) {
        for (const auto* field : steps) {
            const bool selected = field->pstate == state.selected_step;
            if (ImGui::Selectable(caption(*field).c_str(), selected)) state.selected_step = field->pstate;
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    draw_limit_table(state, table, editable, tr("Voltage at this clock step"), "mV", [&](const PascalClockField& field) {
        return field.domain == PascalClockDomain::volt_step && field.pstate == state.selected_step && writable(field);
    });
    ImGui::TextWrapped("%s", tr("The driver picks the voltage of a clock step between its minimum and maximum. "
                                "Raise the minimum to ask for more voltage at that clock."));
}
}

void draw_regulator_top(const PascalClockTable* table) {
    if (!table || !table->ok || !table->regulator_top) return;
    ImGui::TextWrapped(tr("The driver can ask for at most %.2f mV on this card. The BIOS has no higher setting for the voltage chip, "
                          "so a higher offset or limit adds nothing. For more, use the I2C regulator section if it finds the chip."),
                       table->regulator_top / 1000.0);
}

void draw_pascal_clock_changes(const PascalClockTable& table, const std::vector<PascalClockEdit>& edits,
                               const std::optional<PascalClockReference>& reference) {
    for (const auto& edit : edits) {
        const auto row = matching_row(table.fields, edit);
        if (row == table.fields.end()) continue;
        if (firmware_group(edit.domain) == FirmwareGroup::timings) {
            ImGui::Text("%s   %s   %d to %d", timing_row_name(*row).c_str(), domain_name(edit.domain, true), edit.expected, edit.value);
            continue;
        }
        if (firmware_group(edit.domain) != FirmwareGroup::clocks) {
            const bool power = firmware_group(edit.domain) == FirmwareGroup::power;
            const auto name = (power ? limit_name(table, edit.pstate) + "  " :
                edit.domain == PascalClockDomain::volt_step ? step_name(*row) + "  " : std::string()) + row_name(*row, true);
            ImGui::Text("%s   %.2f to %.2f %s", name.c_str(), pascal_clock_display_value(*row, edit.expected),
                        pascal_clock_display_value(*row, edit.value), limit_unit(edit.domain));
            continue;
        }
        const bool ratio = pascal_clock_percent(edit.pstate, edit.kind);
        const char* format = ratio ? "%s  %s %s   %.0f%% to %.0f%%" : "%s  %s %s   %.1f to %.1f MHz";
        ImGui::Text(format, state_name(edit.pstate).c_str(), field_name(edit.domain, table.state_targets ? edit.kind : PascalClockKind::state, table.state_targets).c_str(),
                    ratio ? tr("ratio") : !table.state_targets ? tr("maximum") : edit.kind != PascalClockKind::state ? tr("boost limit") :
                        tr("target"),
                    pascal_clock_display_value(*row, edit.expected),
                    pascal_clock_display_value(*row, edit.value));
        if (ratio && reference && !table.state_targets) {
            const auto estimate = pascal_clock_preview(table, edits, edit.domain, 0, reference->peak_mhz);
            if (estimate.nominal_mhz)
                ImGui::Text(tr("    Estimated P0 target: %.1f MHz"), *estimate.nominal_mhz);
        }
    }
}

PascalClockApply draw_pascal_clock_sliders(PascalClockViewState& state, const PascalClockTable* table,
                               uint64_t generation, bool edit_enabled, bool apply_enabled,
                               const std::optional<PascalClockReference>& reference, std::optional<FirmwareGroup> group) {
    PascalClockApply confirmed;
    state.sync(generation);
    ImGui::PushID("PascalClockSliders");
    const bool titled = !group || *group == FirmwareGroup::limits;  // more than one kind: name each
    const auto in_group = [&](FirmwareGroup wanted) {
        return !group || *group == wanted || (*group == FirmwareGroup::limits && (wanted == FirmwareGroup::power || wanted == FirmwareGroup::voltage));
    };
    if (table && table->ok) {
        state.drafts.erase(std::remove_if(state.drafts.begin(), state.drafts.end(), [&](const PascalClockEdit& draft) {
            const auto row = matching_row(table->fields, draft);
            return row != table->fields.end() && row->current == draft.value;
        }), state.drafts.end());
        const auto draws = [&](FirmwareGroup wanted) {
            return in_group(wanted) && has_firmware_group(table, wanted);
        };
        // A wide page has the voltages beside the power limits and clocks.
        const bool beside = !group && (draws(FirmwareGroup::voltage) || draws(FirmwareGroup::timings)) &&
            (draws(FirmwareGroup::power) || draws(FirmwareGroup::clocks)) &&
            ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 64 &&
            ImGui::BeginTable("firmware_columns", 2, ImGuiTableFlags_SizingStretchSame);
        if (beside) ImGui::TableNextColumn();
        if (draws(FirmwareGroup::power)) {
            if (titled) ImGui::SeparatorText(tr("BIOS power and current limits"));
            draw_power_limits(state, *table, edit_enabled);
        } else if (group == FirmwareGroup::limits) ImGui::TextDisabled("%s", tr("This BIOS has no power limit that Druta can edit."));
        // Going back to a column starts at its top, so the left one is finished first.
        const auto timings = [&] {
            if (!draws(FirmwareGroup::timings)) return;
            if (titled) ImGui::SeparatorText(tr("BIOS memory timing"));
            draw_memory_timings(state, *table, edit_enabled);
        };
        const auto voltages = [&] {
            if (!draws(FirmwareGroup::voltage)) return;
            if (titled) ImGui::SeparatorText(tr("BIOS voltage limits"));
            draw_regulator_top(table);
            draw_limit_table(state, *table, edit_enabled, tr("BIOS voltage limit"), "mV", [](const PascalClockField& field) {
                return firmware_group(field.domain) == FirmwareGroup::voltage && field.domain != PascalClockDomain::volt_step &&
                    field.domain != PascalClockDomain::volt_state && writable(field);
            });
            draw_state_voltages(state, *table, edit_enabled);
            draw_step_voltages(state, *table, edit_enabled);
        };
        if (!beside) voltages();
        if (draws(FirmwareGroup::clocks)) {
            if (titled) ImGui::SeparatorText(tr("BIOS clocks"));
            draw_controls(state, *table, edit_enabled, reference);
        }
        if (beside) { ImGui::TableSetColumnIndex(1); voltages(); }
        timings();
        if (beside) ImGui::EndTable();
    }
    const auto drafted = [&](FirmwareGroup wanted) {
        return std::any_of(state.drafts.begin(), state.drafts.end(), [&](const auto& edit) { return firmware_group(edit.domain) == wanted; });
    };
    if (std::any_of(state.drafts.begin(), state.drafts.end(), [&](const auto& edit) { return in_group(firmware_group(edit.domain)); })) {
        const bool current = state.current(table);
        const bool can_apply = current && edit_enabled && apply_enabled;
        if (!can_apply) state.reviewing = false;
        const char* conflict = table && table->ok ? pascal_clock_conflict(table->fields, state.drafts) : nullptr;
        if (conflict) ImGui::TextWrapped("%s", tr(conflict));
        else if (!current && table && table->ok)
            ImGui::TextWrapped(tr("Clock values or bounds changed. Discard the drafts and stage the changes again."));
        if (state.has_ratio_edit(table) && clock_recovery_boot_supported()) {
            ImGui::Checkbox(tr_label("Use recovery boot for this Apply"), &state.arm_safe_mode);
            if (ImGui::Button(tr_label("View recovery script"))) state.view_recovery_script_requested = true;
            ImGui::TextWrapped(tr("With recovery boot selected, Apply waits for you to run the command shown for this edit. "
                               "It uses Druta-Recovery-Boot.cmd to set a one-time Safe Mode boot. "
                               "A successful Apply restores normal startup. If the PC resets, sign in to the same "
                               "administrator account in Safe Mode and approve cleanup if prompted."));
        } else if (state.has_ratio_edit(table)) {
            state.arm_safe_mode = false;
            ImGui::TextWrapped(tr("On XP x64, use F8 to enter Safe Mode and run Druta's manual cleanup if the display fails."));
        }
        ImGui::BeginDisabled(!can_apply || state.reviewing);
        const bool limits = drafted(FirmwareGroup::power) || drafted(FirmwareGroup::voltage);
        const bool timings = drafted(FirmwareGroup::timings);
        if (ImGui::Button(limits || timings ? tr_label("Review BIOS changes") : tr_label("Review clock changes"))) state.reviewing = true;
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr_label("Discard drafts"))) state.discard();
        if (state.reviewing) {
            draw_pascal_clock_changes(*table, state.drafts, reference);
            ImGui::TextWrapped(tr("Apply restarts the selected GPU. An unstable clock can leave the display black. "
                               "Druta records the original settings before applying the edit."));
            if (limits)
                ImGui::TextWrapped(tr("Higher power, current or voltage limits add heat and can damage the card. "
                                   "Know what its power stage, cables and cooling can carry."));
            if (timings) ImGui::TextWrapped("%s", tr("Memory timings that are too tight cause errors, artifacts or a black display."));
            ImGui::TextWrapped(tr("If Windows cannot start normally, open an administrator command prompt in Safe Mode "
                               "and run druta-ui.exe --recover-clock-overrides from the Druta folder."));
            if (ImGui::Button(tr_label("Apply and refresh selected GPU"))) confirmed = state.confirm(table, can_apply);
        }
    }
    ImGui::PopID();
    return confirmed;
}
}
