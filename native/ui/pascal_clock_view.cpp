// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pascal_clock_view.h"
#include "translations.h"
#include "clock_recovery_boot_bcd.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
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
        default: return "";
    }
}

std::string field_name(PascalClockDomain domain, PascalClockKind kind, bool state_targets) {
    std::string name = domain_name(domain, state_targets);
    if (kind == PascalClockKind::minimum) name += std::string(" ") + tr("min");
    if (kind == PascalClockKind::maximum) name += std::string(" ") + tr("max");
    return name;
}

std::string state_name(int pstate) {
    return pstate == -1 ? tr("All states") : "P" + std::to_string(pstate);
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

double pascal_clock_display_value(const PascalClockField& field, int raw) {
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

bool PascalClockViewState::has_ratio_edit() const {
    return std::any_of(drafts.begin(), drafts.end(), [](const PascalClockEdit& edit) {
        return edit.pstate == -1 && edit.kind == PascalClockKind::state && edit.value != edit.expected &&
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
    const bool arm = arm_safe_mode && has_ratio_edit();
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
    ImGui::TextUnformatted(field_name(field.domain, field.kind, table.state_targets).c_str());
    ImGui::TableSetColumnIndex(1);
    ImGui::BeginDisabled(!editable || stale);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("##slider", &value, field.minimum, field.maximum, " ", ImGuiSliderFlags_NoInput))
        view.stage(field, value);
    ImGui::TableSetColumnIndex(2);
    double number = pascal_clock_display_value(field, value);
    const double step = pascal_clock_display_value(field, 1);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputDouble("##value", &number, step, 0.0, ratio ? "%.0f" : "%.1f",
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
        if (!writable(field)) continue;
        if (field.pstate == -1) (table.state_targets ? shared_limits : ratios) = true;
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
    for (const auto& field : table.fields)
        label_width = std::max(label_width, ImGui::CalcTextSize(field_name(field.domain, field.kind, table.state_targets).c_str()).x);
    const float target_width = ImGui::CalcTextSize("9999.9 MHz").x;
    enum class Group { states, limits, ratios };
    auto draw_group = [&](int pstate, Group group) {
        const bool ratio = group == Group::ratios;
        const auto shown = [&](const PascalClockField& field) {
            const bool percent = pascal_clock_percent(field.pstate, field.kind);
            return field.pstate == pstate && writable(field) && percent == ratio &&
                (ratio || (field.kind != PascalClockKind::state) == (group == Group::limits));
        };
        if (std::none_of(table.fields.begin(), table.fields.end(), shown)) return;
        const float number_width = ratio ? 3 * digit_width : 5 * digit_width + ImGui::CalcTextSize(".").x;
        const float input_width = std::ceil(number_width + input_chrome) + 1;
        const bool estimates = ratio && !table.state_targets;
        const bool compact_ratio = estimates && ImGui::GetContentRegionAvail().x <
            label_width + input_width + target_width + 8 * style.CellPadding.x + 3 * frame_height;
        const bool target_column = estimates && !compact_ratio;
        const char* title = estimates ? tr("GPC ratio") : ratio ? tr("Boost ratio to GPC") : group == Group::limits ? tr("Boost limit") :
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
        ImGui::TextUnformatted(tr("All states"));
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
    }
}
}

PascalClockApply draw_pascal_clock_sliders(PascalClockViewState& state, const PascalClockTable* table,
                               uint64_t generation, bool edit_enabled, bool apply_enabled,
                               const std::optional<PascalClockReference>& reference) {
    PascalClockApply confirmed;
    state.sync(generation);
    ImGui::PushID("PascalClockSliders");
    if (table && table->ok) {
        state.drafts.erase(std::remove_if(state.drafts.begin(), state.drafts.end(), [&](const PascalClockEdit& draft) {
            const auto row = matching_row(table->fields, draft);
            return row != table->fields.end() && row->current == draft.value;
        }), state.drafts.end());
        draw_controls(state, *table, edit_enabled, reference);
    }
    if (!state.drafts.empty()) {
        const bool current = state.current(table);
        const bool can_apply = current && edit_enabled && apply_enabled;
        if (!can_apply) state.reviewing = false;
        const char* conflict = table && table->ok ? pascal_clock_conflict(table->fields, state.drafts) : nullptr;
        if (conflict) ImGui::TextWrapped("%s", tr(conflict));
        else if (!current && table && table->ok)
            ImGui::TextWrapped(tr("Clock values or bounds changed. Discard the drafts and stage the changes again."));
        if (state.has_ratio_edit() && clock_recovery_boot_supported()) {
            ImGui::Checkbox(tr_label("Use recovery boot for this Apply"), &state.arm_safe_mode);
            if (ImGui::Button(tr_label("View recovery script"))) state.view_recovery_script_requested = true;
            ImGui::TextWrapped(tr("With recovery boot selected, Apply waits for you to run the command shown for this edit. "
                               "It uses Druta-Recovery-Boot.cmd to set a one-time Safe Mode boot. "
                               "A successful Apply restores normal startup. If the PC resets, sign in to the same "
                               "administrator account in Safe Mode and approve cleanup if prompted."));
        } else if (state.has_ratio_edit()) {
            state.arm_safe_mode = false;
            ImGui::TextWrapped(tr("On XP x64, use F8 to enter Safe Mode and run Druta's manual cleanup if the display fails."));
        }
        ImGui::BeginDisabled(!can_apply || state.reviewing);
        if (ImGui::Button(tr_label("Review clock changes"))) state.reviewing = true;
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr_label("Discard drafts"))) state.discard();
        if (state.reviewing) {
            for (const auto& edit : state.drafts) {
                const auto row = matching_row(table->fields, edit);
                if (row == table->fields.end()) continue;
                const bool ratio = pascal_clock_percent(edit.pstate, edit.kind);
                const char* format = ratio ? "%s  %s %s   %.0f%% to %.0f%%" : "%s  %s %s   %.1f to %.1f MHz";
                ImGui::Text(format, state_name(edit.pstate).c_str(), field_name(edit.domain, edit.kind, table->state_targets).c_str(),
                            ratio ? tr("ratio") : edit.kind != PascalClockKind::state ? tr("boost limit") :
                                table->state_targets ? tr("target") : tr("maximum"),
                            pascal_clock_display_value(*row, edit.expected),
                            pascal_clock_display_value(*row, edit.value));
                if (ratio && reference && !table->state_targets) {
                    const auto estimate = pascal_clock_preview(*table, state.drafts, edit.domain, 0, reference->peak_mhz);
                    if (estimate.nominal_mhz)
                        ImGui::Text(tr("    Estimated P0 target: %.1f MHz"), *estimate.nominal_mhz);
                }
            }
            ImGui::TextWrapped(tr("Apply restarts the selected GPU. An unstable clock can leave the display black. "
                               "Druta records the original settings before applying the edit."));
            ImGui::TextWrapped(tr("If Windows cannot start normally, open an administrator command prompt in Safe Mode "
                               "and run druta-ui.exe --recover-clock-overrides from the Druta folder."));
            if (ImGui::Button(tr_label("Apply and refresh selected GPU"))) confirmed = state.confirm(table, can_apply);
        }
    }
    ImGui::PopID();
    return confirmed;
}
}
