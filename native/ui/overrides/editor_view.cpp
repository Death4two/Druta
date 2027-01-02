// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "editor_view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <imgui.h>
#include <imgui_internal.h>

#include "classic_layout.h"
#include "classic_section.h"
#include "core_curve.h"
#include "limits.h"
#include "translations.h"

namespace druta::ui::overrides {
namespace {

const ImVec4 kWarning(1.0f, 0.74f, 0.26f, 1.0f), kProblem(1.0f, 0.36f, 0.36f, 1.0f);

void paragraph(const char* text, const ImVec4* colour = nullptr) {
    if (!*text) return;
    if (colour) ImGui::PushStyleColor(ImGuiCol_Text, *colour);
    ImGui::PushTextWrapPos(classic_fonts.classic ? ImGui::GetCursorPosX() + classic_px(classic_section_note_wrap) : 0);
    if (classic_fonts.classic) classic_text(text);
    else ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    if (colour) ImGui::PopStyleColor();
}
template <typename... Values>
void paragraph(const ImVec4* colour, const char* format, const Values&... values) {
    std::string text(static_cast<std::size_t>(std::max(0, std::snprintf(nullptr, 0, tr(format), values...))), '\0');
    std::snprintf(text.data(), text.size() + 1, tr(format), values...);
    paragraph(text.c_str(), colour);
}

// The tooltip of the last item, also when it is disabled.
void hint(const char* text) {
    if (text && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
}
bool button(const char* label, bool enabled, const char* why_not = nullptr) {
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::Button(tr_label(label));
    ImGui::EndDisabled();
    if (!enabled) hint(why_not);
    return pressed && enabled;
}
template <typename Body>
void section(const char* label, bool open_first, const Body& body) {
    const ImGuiTreeNodeFlags flags = open_first ? ImGuiTreeNodeFlags_DefaultOpen : 0;
    if (classic_fonts.classic) {
        if (const ClassicSection header(label, 1, nullptr, flags); header) body();
    } else if (ImGui::CollapsingHeader(label, flags)) {
        body();
    }
}

// ---- actions --------------------------------------------------------------------------------------------------------

constexpr const char *kApplyTitle = "Apply and restart the GPU?", *kRestoreTitle = "Restore and restart the GPU?";

void confirm(Editor& editor, EditorActions& actions, bool restore, bool allowed) {
    ImGui::SetNextWindowSizeConstraints(ImVec2(classic_px(420), 0), ImVec2(classic_px(620), FLT_MAX));
    if (!ImGui::BeginPopupModal(tr_label(restore ? kRestoreTitle : kApplyTitle), nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::PushTextWrapPos(classic_px(580));
    ImGui::TextUnformatted(tr("Druta closes and the selected GPU restarts. The screen may go black for some seconds. "
                              "Windows is not restarted."));
    ImGui::TextUnformatted(tr("Your clock, voltage, power and fan settings are set again afterwards."));
    ImGui::Spacing();
    ImGui::TextUnformatted(restore ? tr("If the original settings cannot be verified afterwards, Druta reports that "
                                        "recovery is still required.")
                                   : tr("A failed change is undone automatically. If that cannot be verified, Druta "
                                        "reports that recovery is required."));
    ImGui::Spacing();
    ImGui::Text(tr("If Druta does not reopen, run it with --registry-recover %s to restore the saved settings."),
                editor.data().slot.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Separator();
    if (ImGui::Button(tr_label("Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape) || !allowed) {
        ImGui::CloseCurrentPopup();
    } else {
        ImGui::SameLine();
        if (ImGui::Button(tr_label(restore ? "Restore and restart GPU" : "Apply and restart GPU"))) {
            ImGui::CloseCurrentPopup();
            const Json receipt = restore ? editor.data().receipt : editor.preview();
            editor.begin(Editor::State::launching);
            (restore ? actions.restore : actions.apply)(receipt);
        }
    }
    ImGui::EndPopup();
}

void draw_actions(Editor& editor, EditorActions& actions) {
    const bool idle = !actions.busy && !editor.busy(), writes = idle && actions.unlocked;
    const char* locked = actions.unlocked ? nullptr : tr("Unlock controls first.");
    char correct[256] = "";
    if (editor.problems())
        std::snprintf(correct, sizeof(correct), tr("Correct the marked values first: %zu."), editor.problems());

    if (button("Read current fields", idle && actions.refresh)) {
        editor.begin(Editor::State::reading);
        actions.refresh();
    }
    ImGui::SameLine();
    if (button("Preview changes", writes && editor.can_preview() && actions.prepare,
               locked ? locked : *correct ? correct : editor.edited() ? nullptr : tr("No fields changed."))) {
        Json edit = editor.edit();
        editor.begin(Editor::State::preparing);
        actions.prepare(std::move(edit));
    }
    ImGui::SameLine();
    const char* administrator =
        actions.administrator ? nullptr : tr("Administrator rights are required to change GPU registry settings.");
    const bool apply = writes && actions.administrator && editor.can_apply() && actions.apply;
    const bool restore = writes && actions.administrator && editor.can_restore() && actions.restore;
    if (button("Apply and restart GPU", apply,
               locked                ? locked
               : administrator       ? administrator
               : editor.can_apply()  ? nullptr
                                     : tr("Preview changes before applying.")))
        ImGui::OpenPopup(tr_label(kApplyTitle));
    ImGui::SameLine();
    if (button("Restore previous registry settings", restore,
               locked ? locked : editor.can_restore() ? administrator : tr("No saved transaction to restore.")))
        ImGui::OpenPopup(tr_label(kRestoreTitle));
    confirm(editor, actions, false, apply);
    confirm(editor, actions, true, restore);
    paragraph(correct, &kProblem);
    if (administrator && (editor.can_apply() || editor.can_restore())) paragraph(administrator, &kWarning);
}

// A complete BIOS from a file, for the cards that can load one.
void draw_bios_file(Editor& editor, EditorActions& actions) {
    if (!editor.takes_bios_file()) return;
    section(tr_label("BIOS file (experimental)##overrides"), false, [&] {
        paragraph(tr("Use a complete BIOS file instead of the BIOS on the card. The card is not flashed: the driver takes the "
                     "file from the registry when the GPU starts, and Restore takes it away again. Restore other BIOS "
                     "changes first. Not tested on a card."));
        const bool idle = !actions.busy && !editor.busy();
        if (button("Choose BIOS file...", idle && actions.unlocked && actions.choose_bios,
                   actions.unlocked ? nullptr : tr("Unlock controls first.")))
            actions.choose_bios();
        ImGui::SameLine();
        ImGui::BeginDisabled(!idle);
        bool allow = editor.different_bios_allowed();
        if (ImGui::Checkbox(tr_label("Allow a different BIOS"), &allow)) editor.allow_different_bios(allow);
        hint(tr("Without this tick only a file of the BIOS that runs now is accepted. The file must be for the same GPU "
                "in any case."));
        if (!editor.bios_file().empty()) {
            ImGui::TextUnformatted(editor.bios_file().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(tr_label("Remove"))) editor.set_bios_file("");
        }
        ImGui::EndDisabled();
    });
}

// ---- fields ----------------------------------------------------------------------------------------------------------

void field_hint(const EditorField& field) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || !ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(classic_px(420));
    if (field.kind == EditorField::Kind::choice) ImGui::TextUnformatted(tr("Select an explicit startup setting."));
    else ImGui::Text(tr("Stored: %s"), field.stored.c_str());
    if (!field.raw.empty()) ImGui::Text(tr("Raw Q4.12: %s / 4096"), field.raw.c_str());
    if (!field.reason.empty()) ImGui::TextUnformatted(tr(field.reason.c_str()));
    ImGui::TextUnformatted(tr("Driver and hardware behavior may impose additional limits."));
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

void draw_input(Editor& editor, EditorField& field, float width) {
    if (field.explicit_selection) {
        bool selected = field.selected;
        if (ImGui::Checkbox(tr_label("Set"), &selected)) editor.set_selected(field, selected);
        field_hint(field);
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(field.explicit_selection && !field.selected);
    if (field.kind == EditorField::Kind::flag) {
        bool on = field.on;
        if (ImGui::Checkbox("##value", &on)) editor.set_flag(field, on);
    } else if (field.kind == EditorField::Kind::choice) {
        ImGui::SetNextItemWidth(std::min(classic_px(300), width));
        if (ImGui::BeginCombo("##value", tr(field.choices[field.choice].label))) {
            for (std::size_t i = 0; i < field.choices.size(); ++i)
                if (ImGui::Selectable(tr(field.choices[i].label), i == field.choice)) editor.set_choice(field, i);
            ImGui::EndCombo();
        }
    } else {
        char typed[64];
        std::snprintf(typed, sizeof(typed), "%s", field.text.c_str());
        ImGui::SetNextItemWidth(std::min(classic_px(135), width));
        if (ImGui::InputText("##value", typed, sizeof(typed))) editor.set_text(field, typed);
    }
    ImGui::EndDisabled();
    field_hint(field);
    if (field.kind == EditorField::Kind::number) {
        ImGui::SameLine();
        ImGui::TextUnformatted(tr(field.unit.c_str()));
    }
    if (field.value.is_null() && field.problem.empty()) return;
    ImGui::SameLine();
    if (ImGui::SmallButton(tr_label("Reset"))) editor.reset(field);
}

// Name, stored value, the input of an editable field; below them what is wrong with the draft,
// why the field is read-only and what must be known about it.
void draw_field(Editor& editor, EditorField& field, bool with_detail) {
    const float left = ImGui::GetCursorPosX(), width = ImGui::GetContentRegionAvail().x;
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float stored = left + std::min(classic_px(330), width * 0.4f);
    const float input = stored + std::min(classic_px(160), width * 0.2f);
    const bool pending = !field.value.is_null() || !field.problem.empty();
    const auto cell = [&](const char* text, float end, const ImVec4* colour) {
        if (colour) ImGui::PushStyleColor(ImGuiCol_Text, *colour);
        ImGui::PushTextWrapPos(end - gap);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        if (colour) ImGui::PopStyleColor();
    };
    ImGui::BeginGroup();
    cell(tr(field.label.c_str()), stored, pending ? &classic_accent_text : nullptr);
    ImGui::SameLine(stored);
    cell(field.stored.c_str(), input, nullptr);
    if (field.editable) {
        ImGui::SameLine(input);
        draw_input(editor, field, left + width - input);
    }
    ImGui::EndGroup();
    paragraph(field.problem.c_str(), &kProblem);
    if (!field.editable) paragraph(tr(field.reason.c_str()), &classic_dim_text);
    if (with_detail) paragraph(field.detail.c_str(), &classic_dim_text);
}

void draw_section(Editor& editor, EditorSection& group) {
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const std::string* detail = nullptr;
    for (const std::size_t index : group.shown) {
        EditorField& field = group.fields[index];
        // One explanation serves the run of fields it applies to.
        const bool with_detail = !field.detail.empty() && (!detail || *detail != field.detail);
        detail = &field.detail;
        const float top = ImGui::GetCursorPosY();
        if (field.height > spacing && !ImGui::IsRectVisible(ImVec2(1, field.height))) {
            ImGui::Dummy(ImVec2(0, field.height - spacing));
            continue;
        }
        ImGui::PushID(field.key.c_str());
        draw_field(editor, field, with_detail);
        ImGui::PopID();
        field.height = ImGui::GetCursorPosY() - top;
    }
}

void draw_fields(Editor& editor) {
    if (editor.sections().empty()) return;
    paragraph(tr("Experimental fields: BIOS bytes are verified after restart. Understood power/current policies, "
                 "core/memory offset ranges, constant VMIN/OV and ALT addends, fan bounds/PWM/temperatures, operating "
                 "temperature and the performance-limit flags are checked through the driver. Other fields still need "
                 "separate runtime-effect validation."));
    char filter[96];
    std::snprintf(filter, sizeof(filter), "%s", editor.filter().c_str());
    ImGui::SetNextItemWidth(classic_px(300));
    if (ImGui::InputTextWithHint("##filter", tr("Filter fields by name"), filter, sizeof(filter)))
        editor.set_filter(filter);
    const bool filtered = !editor.filter().empty();
    bool any = false;
    ImGui::BeginDisabled(editor.busy());
    for (EditorSection& group : editor.sections()) {
        if (group.shown.empty()) continue;
        any = true;
        // While a filter is set the sections have their own open state, so clearing it brings the old one back.
        char label[192], edited[64] = "";
        if (group.edited) std::snprintf(edited, sizeof(edited), tr(" - %zu edited"), group.edited);
        std::snprintf(label, sizeof(label), "%s (%zu)%s###%s%s", tr(group.name.c_str()), group.shown.size(), edited,
                      filtered ? "found " : "", group.name.c_str());
        section(label, filtered, [&] { draw_section(editor, group); });
    }
    ImGui::EndDisabled();
    if (!any) paragraph(tr("No field matches the filter."));
    for (const std::string& note : editor.notes()) paragraph(note.c_str(), &classic_dim_text);
}

void draw_difr(const Editor& editor) {
    const std::string& error = editor.data().error(Part::difr);
    if (editor.difr_text().empty() && error.empty()) return;
    section(tr_label("DIFR configured state##overrides"), false, [&] {
        paragraph(tr("The loaded P-state to LPWR mapping and configured DFPR/MS DIFR support. These values describe "
                     "configuration, not the current P-state, residency or measured power savings. DIFR entry and "
                     "subfeature disables are fields above and need a preview and a GPU restart."));
        if (!error.empty()) {
            paragraph(&kProblem, "DIFR configuration read unavailable: %s", error.c_str());
            if (!editor.difr_text().empty()) paragraph(tr("Previous read; refresh failed:"));
        }
        ImGui::TextUnformatted(editor.difr_text().c_str());
    });
}

void draw_status(Editor& editor, const EditorActions& actions) {
    paragraph(editor.status().empty() ? tr("Read fields to inspect this adapter.") : editor.status().c_str(),
              editor.status_ok() ? nullptr : &kProblem);
    if (!actions.last_recovery.empty())
        paragraph(nullptr, "Last device recovery (historical): %s", actions.last_recovery.c_str());
    if (editor.can_restore() && !editor.data().slot.empty() && (member(editor.data().receipt, kOneStart) != true || member(editor.data().receipt, "parent").is_string()))
        paragraph(&classic_dim_text,
                  "If Druta or this GPU does not start, run Druta with --registry-recover %s to restore the saved "
                  "settings.",
                  editor.data().slot.c_str());
    if (!editor.summary().empty()) {
        if (ImGui::BeginChild("preview", ImVec2(0, classic_px(220)), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY))
            for (const std::string& line : editor.summary()) ImGui::TextWrapped("%s", line.c_str());
        ImGui::EndChild();
    }
}

// ---- Boost Lock+ -------------------------------------------------------------------------------------------------------

void draw_boost_lock(Editor& editor, EditorActions& actions, bool compact) {
    using Direct = Editor::Direct;
    EditorField* field = editor.find(kBoostLock);
    if (!field) {
        editor.direct = Direct::none;
        return;
    }
    const bool on = member(field->record, "current") == true;
    if (!on && !field->editable) return;
    const bool boost_only = member(field->record, kBoostOnly) == true;
    // The popup belongs to draw_actions(), which runs in the same window.
    if (editor.direct == Direct::preparing && editor.state() == Editor::State::prepared) {
        editor.direct = Direct::asking;
        ImGui::OpenPopup(tr_label(kApplyTitle));
    } else if (editor.direct == Direct::asking && !ImGui::IsPopupOpen(tr_label(kApplyTitle))) {
        editor.direct = Direct::none;
        if (editor.state() == Editor::State::prepared) editor.reset(*field);
    } else if (editor.direct == Direct::preparing && !editor.busy()) {
        editor.direct = Direct::none;  // the status says why
        editor.take_back(*field);
    }
    const auto beside = [&](const char* label) {
        if (compact) same_line_if_fits(ImGui::CalcTextSize(tr(label)).x + 2 * ImGui::GetStyle().FramePadding.x);
    };
    // Temp Boost of these BIOSes changes no temperature input, so there is nothing to warn of.
    const char* warning = tr("Warning: this messes with temperature readings and makes them inaccurate.");
    if (compact && !boost_only) {  // on the line of the panel's heading
        if (fits_same_line(ImGui::CalcTextSize(warning).x + classic_px(16))) ImGui::SameLine(0, classic_px(24));
        ImGui::AlignTextToFramePadding();
    }
    if (!boost_only) paragraph(warning, &kWarning);
    // On the warning and on the button itself, where that has no reason of its own to show.
    // The newest change is this one: Restore undoes it, and it says which button turned it on.
    const bool newest = member(member(editor.data().receipt, "changes"), kBoostLock) == true;
    const bool temperature_only = boost_only || (on && newest && member(editor.data().receipt, kTemperatureOnly) == true);
    const char* about = tr("Keeps the core, crossbar and SYS clocks from dropping when the GPU gets warm, and holds the core clock at its "
            "highest point. The hold follows the core offset.\nThe GPU stays at full clocks and uses more power when idle. "
            "It may be less stable when hot. Not tested under load.\nRestarts the GPU and stays on until you turn it off, use Reset controls or restart Windows.");
    const char* about_temperature = boost_only ? tr(kBoostOnlyText) : tr("The same temperature change as Boost Lock+ and nothing else: the core, crossbar and SYS clocks are "
            "calculated for -5 C, so they do not drop when the GPU gets warm.\nIt does not hold a clock or a voltage, and the GPU "
            "still lowers its clocks when idle. It may be less stable when hot.\nRestarts the GPU and stays on until you "
            "turn it off, use Reset controls or restart Windows.");
    if (!boost_only) hint(temperature_only ? about_temperature : about);
    const char* turn_off = temperature_only ? "Turn off Temp Boost" : "Turn off Boost Lock+";
    if (!boost_only) beside(on ? turn_off : "Boost Lock+");
    const bool ready = !actions.busy && !editor.busy() && actions.unlocked && actions.administrator;
    const char* why_not = !actions.unlocked        ? tr("Unlock controls first.")
                          : !actions.administrator ? tr("Administrator rights are required to change GPU registry settings.")
                                                   : nullptr;
    if (on) {
        if (button(turn_off, ready && newest && editor.can_restore() && actions.restore,
                   why_not ? why_not : tr("Restore the newer BIOS changes first.")))
            ImGui::OpenPopup(tr_label(kRestoreTitle));
        if (boost_only) {
            if (!why_not && newest) hint(about_temperature);
            return;
        }
        beside("Lock maximum clock");
        // The button stays while it is held, and the text is beside it: nothing below moves when the hold
        // makes way for a write and comes back.
        if (button("Lock maximum clock", !actions.held_max && !actions.busy && !editor.busy() && actions.unlocked && actions.lock_max,
                   !actions.unlocked ? tr("Unlock controls first.") : nullptr))
            actions.lock_max();
        const auto held_text = [&] {
            if (!actions.held_max) return;
            char text[256];
            std::snprintf(text, sizeof(text), tr(actions.held_max->steady ? "Core clock kept steady at about %.0f MHz, held at %.0f mV."
                                                       : "Core clock held at its highest point, about %.0f MHz at %.0f mV."),
                          actions.held_max->mhz, actions.held_max->mv);
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            paragraph(text);
        };
        if (!compact) held_text();
        if (actions.set_steady && (!temperature_only || actions.held_max)) {
            if (compact) same_line_if_fits(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(tr("Keep clock steady")).x);
            ImGui::BeginDisabled(actions.busy || editor.busy() || !actions.unlocked);
            bool steady = actions.keep_steady;
            if (ImGui::Checkbox(tr_label("Keep clock steady"), &steady)) actions.set_steady(steady);
            ImGui::EndDisabled();
            hint(tr("Keeps the set core clock from dropping under load: the top of the V/F curve becomes flat and the core "
                    "voltage gets a lower limit. The clock is usually a few steps lower than without it.\nCurve points just below are raised "
                    "to that clock, a small overclock there.\nTurning it on also sets the "
                    "voltage boost to its maximum if that allows a higher clock.\nThe measured clock can still dip a little."));
        }
        if (compact) held_text(); // last, so that nothing moves when it comes and goes
    } else {
        // Other changed values come along: one restart loads both.
        const char* reason = why_not ? why_not : editor.problems() ? tr("Correct the values marked in BIOS limits first.") : nullptr;
        bool pressed = false;
        if (!boost_only) {
            pressed = button("Boost Lock+", ready && !editor.problems() && actions.prepare, reason);
            if (!reason) hint(about);
            if (compact) beside("Temp Boost");
            else ImGui::SameLine();
        }
        const bool temperature = button("Temp Boost", ready && !editor.problems() && actions.prepare, reason);
        if (!reason) hint(about_temperature);
        if (pressed || temperature) {
            editor.set_flag(*field, true);
            Json edit = editor.edit();
            if (temperature) edit[kTemperatureOnly] = true;
            editor.begin(Editor::State::preparing);
            editor.direct = Direct::preparing;
            actions.prepare(std::move(edit));
        }
    }
    if (member(field->record, "crossbar_and_sys") == false)
        paragraph(tr("With this BIOS it covers only the core clock, not the crossbar and SYS clocks."));
    if (!compact) ImGui::Separator();
}

// ---- the short table ---------------------------------------------------------------------------------------------------

void wrapped_hint(const char* text) {
    if (!text || !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || !ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(classic_px(420));
    ImGui::TextUnformatted(tr(text));
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}
void limit_input(Editor& editor, const LimitRow& row, std::size_t index, bool compact) {
    const LimitCell& cell = row.cells[index];
    EditorField& field = cell.field();
    if (field.kind == EditorField::Kind::choice) {
        ImGui::SetNextItemWidth(classic_px(compact ? 140.0f : 240.0f));
        if (ImGui::BeginCombo("##value", tr(field.choices[field.choice].label))) {
            for (std::size_t i = 0; i < field.choices.size(); ++i)
                if (ImGui::Selectable(tr(field.choices[i].label), i == field.choice)) editor.set_choice(field, i);
            ImGui::EndCombo();
        }
        return;
    }
    const std::string shown = shown_text(cell);
    char typed[64];
    std::snprintf(typed, sizeof(typed), "%s", shown.c_str());
    ImGui::SetNextItemWidth(classic_px(row.cells.size() > 1 || compact ? 74.0f : 90.0f));
    const bool above = limit_ceiling_exceeded(row, shown);
    if (above) ImGui::PushStyleColor(ImGuiCol_Text, kWarning);
    const bool edited = ImGui::InputText("##value", typed, sizeof(typed), ImGuiInputTextFlags_AutoSelectAll);
    if (above) ImGui::PopStyleColor();
    if (edited && shown != typed) type_limit(editor, cell, typed);
    if (index == 0 && ImGui::IsItemDeactivatedAfterEdit()) raise_maximum(editor, row);
    if (above) wrapped_hint("Above the limit in this row: the driver will not use the part above it.");
}
// outer: its width, or 0 for that of its content. Returns the width that its content needs.
float draw_limit_rows(Editor& editor, const std::vector<const LimitRow*>& rows, bool maxima, bool compact, float outer) {
    const auto width = [&](float value) { return compact ? 0.0f : classic_px(value); }; // 0: as wide as its content
    if (!ImGui::BeginTable("limits", maxima ? 5 : 4,
                           ImGuiTableFlags_RowBg | (outer > 0 ? ImGuiTableFlags_SizingStretchProp
                                                              : ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoHostExtendX),
                           ImVec2(outer, 0)))
        return 0;
    ImGui::TableSetupColumn(tr("Setting"), 0, width(215));
    ImGui::TableSetupColumn(tr_label("Default##limits"), 0, width(110));
    ImGui::TableSetupColumn(tr("Now"), 0, width(110));
    if (maxima) ImGui::TableSetupColumn(tr(compact ? "Maximum" : "Highest possible"), 0, width(130));
    ImGui::TableSetupColumn(tr("New value"));
    ImGui::TableHeadersRow();
    const auto text = [](const std::string& value, const ImVec4* colour = nullptr) {
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        if (colour) ImGui::PushStyleColor(ImGuiCol_Text, *colour);
        ImGui::TextUnformatted(value.empty() ? "--" : value.c_str());
        if (colour) ImGui::PopStyleColor();
    };
    for (const LimitRow* shown : rows) {
        const LimitRow& row = *shown;
        const bool changed = std::any_of(row.cells.begin(), row.cells.end(), limit_changed);
        ImGui::PushID(row.label);
        ImGui::TableNextRow();
        text(tr(row.label), changed ? &classic_accent_text : nullptr);
        wrapped_hint(row.hint);
        text(row.original, &classic_dim_text);
        text(row.active);
        if (maxima) text(row.maximum, &classic_dim_text);
        ImGui::TableNextColumn();
        if (row.cells.empty()) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", tr("fixed by the BIOS"));
            wrapped_hint(row.reason);
        }
        for (std::size_t i = 0; i < row.cells.size(); ++i) {
            if (i) ImGui::SameLine();
            ImGui::PushID(static_cast<int>(i));
            limit_input(editor, row, i, compact);
            ImGui::PopID();
        }
        if (!row.unit.empty()) {
            ImGui::SameLine();
            ImGui::TextUnformatted(tr(row.unit.c_str()));
        }
        if (changed) {
            ImGui::SameLine();
            if (ImGui::SmallButton(tr_label("Reset")))
                for (const LimitCell& cell : row.cells) reset_limit(editor, cell);
        }
        for (const LimitCell& cell : row.cells) {
            const std::string problem = limit_problem(cell);
            if (problem.empty()) continue;
            ImGui::PushStyleColor(ImGuiCol_Text, kProblem);
            ImGui::TextUnformatted(problem.c_str());
            ImGui::PopStyleColor();
            break;
        }
        ImGui::PopID();
    }
    ImGuiTable* table = ImGui::GetCurrentTable();
    ImGui::EndTable();
    // Not ColumnsAutoFitWidth: for stretched columns that follows the width they have now.
    float needed = table->OuterPaddingX * 2 + (table->CellSpacingX1 + table->CellSpacingX2) * static_cast<float>(table->ColumnsCount - 1);
    for (int i = 0; i < table->ColumnsCount; ++i)
        needed += table->CellPaddingX * 2 + ImGui::TableGetColumnWidthAuto(table, &table->Columns[i]);
    return needed;
}
void draw_limit_group(Editor& editor, const std::vector<LimitRow>& rows, const char* group, bool compact) {
    std::vector<const LimitRow*> own;
    for (const LimitRow& row : rows) if (std::strcmp(row.group, group) == 0) own.push_back(&row);
    const bool maxima = std::any_of(own.begin(), own.end(), [](const LimitRow* row) { return !row->maximum.empty(); });
    const std::size_t blocks = !compact ? 1 : std::clamp<std::size_t>(
        static_cast<std::size_t>(ImGui::GetContentRegionAvail().x / classic_px(420)), 1, 3);
    const std::size_t each = (own.size() + blocks - 1) / blocks;
    // Side by side they fill the width: each has what its content needs, known from the frame before, and an
    // equal part of the rest.
    const float gap = classic_px(16);
    const auto needed = [&](std::size_t first) {
        ImGui::PushID(static_cast<int>(first));
        float* width = ImGui::GetStateStorage()->GetFloatRef(ImGui::GetID("needed-width"));
        ImGui::PopID();
        return width;
    };
    const float available = ImGui::GetContentRegionAvail().x;
    float rest = available + gap;
    std::size_t tables = 0;
    for (std::size_t first = 0; first < own.size(); first += each, ++tables) rest -= *needed(first) + gap;
    const bool beside = rest >= 0;
    for (std::size_t first = 0; first < own.size(); first += each) {
        if (first && beside) ImGui::SameLine(0, gap);
        const float outer = !compact ? 0 : beside ? std::floor(*needed(first) + rest / static_cast<float>(tables)) : available;
        ImGui::PushID(static_cast<int>(first));
        const float width = draw_limit_rows(editor, {own.begin() + static_cast<std::ptrdiff_t>(first),
                own.begin() + static_cast<std::ptrdiff_t>(std::min(own.size(), first + each))}, maxima, compact, outer);
        ImGui::PopID();
        if (width > 0) *needed(first) = width;
    }
}

}  // namespace

void draw_bios_limits(Editor& editor, EditorActions& actions, bool compact, bool boost_only) {
    editor.sync_language();
    ImGui::PushID("bios-limits");
    if (!actions.busy && actions.settled && actions.refresh && editor.read_once()) {
        editor.begin(Editor::State::reading);
        actions.quiet = true;
        actions.refresh();
        actions.quiet = false;
    }
    if (!compact && !boost_only) paragraph(tr("The most used BIOS limits. Preview, then apply: the GPU restarts with the new values and keeps them until "
                 "you restore. The BIOS chip is not written."));
    draw_boost_lock(editor, actions, compact);
    const std::vector<LimitRow> rows = boost_only ? std::vector<LimitRow>{} : limit_rows(editor);
    ImGui::BeginDisabled(editor.busy());
    if (!rows.empty() && ImGui::BeginTabBar("groups")) {
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const char* group = rows[i].group;
            if (i && std::strcmp(group, rows[i - 1].group) == 0) continue;
            const auto edited = std::count_if(rows.begin(), rows.end(), [&](const LimitRow& row) {
                return std::strcmp(row.group, group) == 0 && std::any_of(row.cells.begin(), row.cells.end(), limit_changed);
            });
            char label[128];
            if (edited) std::snprintf(label, sizeof(label), "%s (%d)###%s", tr(group), static_cast<int>(edited), group);
            else std::snprintf(label, sizeof(label), "%s###%s", tr(group), group);
            // The voltages are what most users come for.
            const bool first = std::strcmp(group, "Voltage") == 0 && !ImGui::GetStateStorage()->GetBool(ImGui::GetID("shown"));
            if (first) ImGui::GetStateStorage()->SetBool(ImGui::GetID("shown"), true);
            if (!ImGui::BeginTabItem(label, nullptr, first ? ImGuiTabItemFlags_SetSelected : 0)) continue;
            draw_limit_group(editor, rows, group, compact);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndDisabled();
    std::size_t here = 0;
    for (const LimitRow& row : rows)
        for (const LimitCell& cell : row.cells)
            here += static_cast<std::size_t>(std::count_if(cell.fields.begin(), cell.fields.end(), [](const EditorField* field) {
                return !field->value.is_null() || !field->problem.empty();
            }));
    if (editor.edited() > here)
        paragraph(&kWarning, "%zu more changes from the full list are part of this edit.", editor.edited() - here);
    paragraph(tr(separate_edits(editor)), &kWarning);
    draw_actions(editor, actions);
    if (editor.data().fields_read && boost_only && !editor.find(kBoostLock))
        paragraph(tr("Druta does not know the clock tables in this card's BIOS, so Temp Boost is not available."));
    else if (editor.data().fields_read && rows.empty() && !boost_only) paragraph(tr("Druta does not know these limits in this card's BIOS."));
    else if (compact && fits_same_line(ImGui::CalcTextSize(editor.status().c_str()).x)) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
    }
    draw_status(editor, actions);
    ImGui::PopID();
}

void draw_reset_question(Json& receipt, bool ready, bool administrator,
                         const std::function<void(Json receipt)>& restore_all) {
    if (receipt.is_null()) return;
    const char* title = tr_label("Undo the BIOS changes too?");
    if (!ImGui::IsPopupOpen(title)) {
        if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) return;  // after that one
        ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(classic_px(420), 0), ImVec2(classic_px(620), FLT_MAX));
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::PushTextWrapPos(classic_px(580));
    ImGui::TextUnformatted(tr("BIOS or driver setting changes, for example Boost Lock+, are still active on this card. They go "
                              "back only with a restart of the GPU."));
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Druta closes and the GPU restarts once for each change. The screen may go black for some "
                              "seconds. Windows is not restarted."));
    const char* locked = administrator ? nullptr : tr("Administrator rights are required to change GPU registry settings.");
    if (locked) paragraph(locked, &kWarning);
    ImGui::PopTextWrapPos();
    ImGui::Separator();
    if (ImGui::Button(tr_label("Keep them")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        receipt = nullptr;
        ImGui::CloseCurrentPopup();
    } else {
        ImGui::SameLine();
        if (button("Undo all and restart GPU", ready && administrator && restore_all, locked)) {
            const Json active = std::exchange(receipt, nullptr);
            ImGui::CloseCurrentPopup();
            restore_all(active);
        }
    }
    ImGui::EndPopup();
}

void draw_editor(Editor& editor, EditorActions& actions) {
    editor.sync_language();
    ImGui::PushID("registry-overrides");
    paragraph(tr("Change BIOS defaults, ranges, and driver model inputs used when the GPU starts."));
    paragraph(tr("Apply restarts the selected GPU and reopens Druta. Windows stays running. Changes persist until "
                 "restored. Your clock, voltage, power and fan settings are set again afterwards."));
    draw_actions(editor, actions);
    draw_status(editor, actions);
    draw_bios_file(editor, actions);
    draw_fields(editor);
    draw_difr(editor);
    ImGui::PopID();
}

}  // namespace druta::ui::overrides
