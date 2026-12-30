/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "timings_view.h"
#include "classic_layout.h"
#include "translations.h"
#include "theme.h"
#include <imgui.h>
#include <algorithm>
#include <cstdio>
namespace druta::ui {
namespace {
const ImVec4& good = tones.teal;
const ImVec4 warn{0.96f, 0.72f, 0.37f, 1.0f};
const ImVec4& dim = tones.secondary;
const ImVec4& moved = tones.accent;
float u(float value) { return value * ImGui::GetFontSize() / 18.0f; }

const TimingRequest* request(const std::vector<TimingRequest>& list, const std::string& field) {
    const auto found = std::find_if(list.begin(), list.end(), [&](const auto& r) { return r.field == field; });
    return found == list.end() ? nullptr : &*found;
}
std::string number(const char* form, uint32_t value) {
    char text[96];
    std::snprintf(text, sizeof(text), form, value);
    return text;
}
void tooltip(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip(); ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos(); ImGui::EndTooltip();
}
bool unsupported(const LiveData& data) {
    if (data.timings && data.timings->snapshot.ok) return !data.timings->snapshot.writable;
    return data.clock_architecture && !timing_architecture_writable(*data.clock_architecture);
}
bool at_p0(uint32_t pstate) { return pstate == 0 || pstate == 2; } // compute loads hold P2; the worker checks its clock
const char* p0_text(TimingP0 method) {
    switch (method) {
    case TimingP0::legacy: return "P0 is forced";
    case TimingP0::vf_hold: return "P0 is held by the V/F point hold";
    case TimingP0::clock_lock: return "P0 is held by a clock lock";
    case TimingP0::adaptive_off: return "P0 is held: adaptive clocking is off";
    default: return "P0 is not forced";
    }
}
// The fields of the card, or before the first read those of its generation.
std::vector<TimingField> table_fields(const LiveData& data) {
    std::vector<TimingField> out;
    if (data.timings && data.timings->snapshot.ok) {
        for (const auto& field : data.timings->snapshot.fields) if (!field.structural) out.push_back(field);
        return out;
    }
    const auto arch = data.clock_architecture;
    const auto kind = arch && *arch == DC_ARCH_TESLA ? TimingLayoutKind::tesla
        : arch && !DC_ARCH_BEFORE_PASCAL(*arch) ? TimingLayoutKind::modern : TimingLayoutKind::legacy;
    for (const auto& f : timing_layout(kind).fields) if (!f.structural)
        out.push_back({f.name, f.reg, f.description, f.lo, f.lo + f.width - 1u, (1u << f.width) - 1u, false});
    return out;
}
void field_tooltip(const TimingField& field, const TimingViewData* data, const TimingRequest* edit) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip(); ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
    ImGui::TextUnformatted(field.name.c_str());
    ImGui::TextUnformatted(tr(field.description.c_str()));
    ImGui::Separator();
    const auto now = data ? timing_value(data->snapshot, field.name) : std::nullopt;
    if (now) ImGui::Text(tr("On the card: %u"), *now);
    if (edit) ImGui::TextColored(warn, tr("Not applied yet: %u"), edit->value);
    if (const auto* first = data ? request(data->initial, field.name) : nullptr) ImGui::Text(tr("Stock: %u"), first->value);
    ImGui::Text(tr("Range: 0 to %u"), field.maximum);
    ImGui::TextColored(dim, tr("Register %s, bits %u to %u"), field.reg.c_str(), field.lo, field.hi);
    ImGui::PopTextWrapPos(); ImGui::EndTooltip();
}
void draw_table(TimingsViewState& state, const LiveData& data, bool enabled) {
    const auto* timings = data.timings.get();
    const auto fields = table_fields(data);
    const float value_width = u(84), stock_width = u(52), label_width = u(104), gap = ImGui::GetStyle().ItemSpacing.x;
    const float pair = label_width + stock_width + value_width + gap * 2 + ImGui::GetStyle().CellPadding.x * 2;
    const float room = ImGui::GetContentRegionAvail().x;
    int columns = std::clamp(static_cast<int>(room / pair), 1, 4);
    while (columns == 3) --columns; // four, two or one: blocks of related timings stay whole
    const int rows = (static_cast<int>(fields.size()) + columns - 1) / columns;
    const float width = std::min(room, columns * std::max(pair, u(320)));
    const auto padding = ImGui::GetStyle().CellPadding;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(padding.x, std::min(padding.y, u(3))));
    const bool open = ImGui::BeginTable("timing_table", columns, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter |
            ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings, ImVec2(width, 0));
    ImGui::PopStyleVar();
    if (!open) return;
    // Text that ends where the stock column does.
    const auto stock_text = [&](float value_x, const char* text) {
        ImGui::SameLine(0, 0); ImGui::SetCursorPosX(value_x - gap - ImGui::CalcTextSize(text).x);
        ImGui::TextUnformatted(text);
    };
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    for (int column = 0; column < columns; ++column) {
        ImGui::TableSetColumnIndex(column);
        const float start = ImGui::GetCursorPosX(), value_x = std::max(start + pair - value_width, start + ImGui::GetContentRegionAvail().x - value_width);
        ImGui::TextUnformatted(tr("Timing"));
        stock_text(value_x, tr("Stock"));
        ImGui::SameLine(0, 0); ImGui::SetCursorPosX(value_x + ImGui::GetStyle().FramePadding.x);
        ImGui::TextUnformatted(tr("Now"));
    }
    ImGui::BeginDisabled(!enabled);
    for (int row = 0; row < rows; ++row) {
        ImGui::TableNextRow();
        for (int column = 0; column < columns; ++column) {
            const size_t index = static_cast<size_t>(column) * rows + row;
            ImGui::TableSetColumnIndex(column);
            if (index >= fields.size()) continue;
            const auto& field = fields[index];
            const auto now = timings ? timing_value(timings->snapshot, field.name) : std::nullopt;
            const auto* edit = request(state.edits, field.name);
            const auto* first = timings ? request(timings->initial, field.name) : nullptr;
            ImGui::PushID(field.name.c_str());
            ImGui::BeginGroup();
            const float start = ImGui::GetCursorPosX(), value_x = std::max(start + pair - value_width, start + ImGui::GetContentRegionAvail().x - value_width);
            ImGui::AlignTextToFramePadding();
            const bool changed = now && first && first->value != *now;
            if (edit) ImGui::PushStyleColor(ImGuiCol_Text, warn);
            else if (changed) ImGui::PushStyleColor(ImGuiCol_Text, moved);
            ImGui::TextUnformatted(field.name.c_str());
            stock_text(value_x, first ? std::to_string(first->value).c_str() : "--");
            ImGui::SameLine(0, 0); ImGui::SetCursorPosX(value_x);
            ImGui::SetNextItemWidth(value_width);
            if (!now && !edit) {
                char empty[] = "--";
                ImGui::BeginDisabled();
                ImGui::InputText("##value", empty, sizeof(empty), ImGuiInputTextFlags_ReadOnly);
                ImGui::EndDisabled();
            } else {
                uint32_t value = edit ? edit->value : *now;
                if (ImGui::InputScalar("##value", ImGuiDataType_U32, &value, nullptr, nullptr, "%u", ImGuiInputTextFlags_AutoSelectAll))
                    edit_timing(state, timings->snapshot, field.name, value);
            }
            if (edit || changed) ImGui::PopStyleColor();
            ImGui::EndGroup();
            field_tooltip(field, timings, request(state.edits, field.name));
            ImGui::PopID();
        }
    }
    ImGui::EndDisabled();
    ImGui::EndTable();
}
Command timing_command(Command::Operation operation) { Command c; c.operation = operation; return c; }
}
TimingP0 timing_p0_method(const LiveData& data) {
    const auto& clock = data.frequency;
    if (clock.ownership.mode == FrequencyLockMode::legacy_p0 && clock.ownership.confirmed) return TimingP0::legacy;
    if (data.tuning.owned && data.tuning.confirmed) return TimingP0::vf_hold;
    if ((clock.ownership.mode == FrequencyLockMode::nvml && clock.ownership.confirmed) || clock.current || data.i2c.clock_owned) return TimingP0::clock_lock;
    // A failed read keeps the last answer.
    if (clock.adaptive_available && !clock.adaptive_on) return TimingP0::adaptive_off;
    return TimingP0::none;
}
std::string timing_table_blocked(const TimingsContext& context) {
    const auto& data = context.data;
    if (!context.frequency.connected) return tr("No card is connected.");
    if (unsupported(data)) return tr("This card's memory controller takes no timing changes from outside. They work on GeForce GTX 10 and older cards.");
    const auto* timings = data.timings.get();
    if (timings && !timings->available) return tr(timings->read_error.c_str()) + std::string(".");
    if (!timings || !timings->snapshot.ok) return timings && timings->driver.status == TimingDriverStatus::ready && !timings->read_error.empty()
        ? tr(timings->read_error.c_str()) + std::string(".") : tr("The timings of this card have not been read yet.");
    if (!context.frequency.unlocked) return tr("Unlock controls to change timings.");
    if (timing_p0_method(data) == TimingP0::none) return tr("Force P0 to change timings, so the card keeps them.");
    // A P-state that could not be read just now does not take the table away; the worker checks it before each write.
    if (data.telemetry_valid && (data.telemetry.present & DC_T_PSTATE) && !at_p0(data.telemetry.pstate))
        return tr("The card has not reached P0 yet.");
    return {};
}
void sync_timings_view(TimingsViewState& state, const TimingViewData* data, std::uint64_t generation) {
    if (state.generation != generation) { state = {}; state.generation = generation; }
    if (!data || !data->snapshot.ok) return;
    const auto& snapshot = data->snapshot;
    // At another memory clock the card holds other timings; an equal value there says nothing.
    state.edits.erase(std::remove_if(state.edits.begin(), state.edits.end(), [&](const auto& edit) {
        const auto now = timing_value(snapshot, edit.field);
        // A register that did not answer this time takes no typed value away; Apply refuses it until it does.
        return now && snapshot.top_band && *now == edit.value;
    }), state.edits.end());
}
void edit_timing(TimingsViewState& state, const TimingSnapshot& snapshot, const std::string& name, std::uint32_t value) {
    const auto* field = timing_field(snapshot, name);
    const auto now = timing_value(snapshot, name);
    if (!field || field->structural || !now) return;
    value = std::min(value, field->maximum);
    const auto old = std::find_if(state.edits.begin(), state.edits.end(), [&](const auto& e) { return e.field == name; });
    if (value == *now) { if (old != state.edits.end()) state.edits.erase(old); }
    else if (old != state.edits.end()) old->value = value;
    else state.edits.push_back({name, value});
}
void note_timings(TimingsViewState& state, const TimingViewData* data, std::string message, bool ok) {
    state.notice = std::move(message); state.notice_ok = ok; state.notice_revision = data ? data->revision : 0;
}
void load_timing_values(TimingsViewState& state, const TimingViewData& data, const ProfileJson& document) {
    const auto values = timing_profile_values(document, data.snapshot);
    state.edits.clear();
    if (data.snapshot.top_band) for (const auto& value : values) edit_timing(state, data.snapshot, value.field, value.value);
    else state.edits = values;
    const auto saved = timing_profile_memory(document), now = data.snapshot.top_band ? data.snapshot.memory_after_mhz : std::nullopt;
    if (!state.edits.empty() && saved && now && (*saved > *now + 5 || *now > *saved + 5)) {
        char text[512]{};
        std::snprintf(text, sizeof(text), tr("Timings loaded into the table, but they were saved at %u MHz memory clock and the card is at %u MHz."), *saved, *now);
        note_timings(state, &data, text, false);
        return;
    }
    note_timings(state, &data, state.edits.empty() ? tr("The card already uses the timings of this file.")
        : tr("Timings loaded into the table. Apply writes them to the card."), true);
}
TimingsViewOutput draw_timings(TimingsViewState& state, const TimingsContext& context) {
    TimingsViewOutput out;
    const auto& data = context.data;
    const auto* timings = data.timings.get();
    sync_timings_view(state, timings, context.generation);
    const bool busy = context.frequency.busy, ready = timings && timings->driver.status == TimingDriverStatus::ready;
    const bool read = timings && timings->snapshot.ok, blocked_generation = unsupported(data);
    const auto method = timing_p0_method(data);

    // The card and its clock state.
    std::string card = data.identity.name[0] ? data.identity.name : "GPU";
    if (read && !timings->snapshot.codename.empty()) card += "  |  " + timings->snapshot.codename;
    ImGui::TextUnformatted(card.c_str());
    if (data.telemetry_valid && (data.telemetry.present & DC_T_PSTATE)) {
        ImGui::SameLine(0, u(18));
        ImGui::TextColored(data.telemetry.pstate == 0 ? good : warn, "P%u", data.telemetry.pstate);
    }
    if (data.telemetry_valid && (data.telemetry.present & DC_T_MEM)) {
        ImGui::SameLine(0, u(18));
        ImGui::TextColored(dim, tr("Memory %u MHz"), data.telemetry.mem);
    }
    if (!blocked_generation) {
        // The ways to keep P0 this card offers.
        const auto& clock = data.frequency;
        const bool may_change = context.frequency.connected && context.frequency.unlocked && !busy;
        if (clock.legacy_available) {
            bool forced = clock.ownership.mode == FrequencyLockMode::legacy_p0;
            ImGui::BeginDisabled(!may_change || (!forced && !clock.legacy_known));
            if (ImGui::Checkbox(tr_label("Force P0"), &forced)) out.frequency.push_back({forced ? FrequencyLockAction::legacy_p0 : FrequencyLockAction::release});
            ImGui::EndDisabled();
            tooltip(tr("Holds the card at P0 with its memory at full clock, so it keeps the timings you apply. Releasing it lets the driver load its own timings again."));
        } else {
            ImGui::BeginDisabled(busy);
            if (ImGui::Button(tr_label("Frequency locks..."))) out.frequency_locks = true;
            ImGui::EndDisabled();
        }
        if (!context.adaptive_shown) {
            const auto adaptive = draw_adaptive_clocking_gate(clock, context.frequency, false);
            out.frequency.insert(out.frequency.end(), adaptive.begin(), adaptive.end());
        }
        ImGui::SameLine(0, u(18)); ImGui::AlignTextToFramePadding();
        ImGui::TextColored(method == TimingP0::none ? warn : good, "%s", tr(p0_text(method)));
    }

    if (!blocked_generation && !ready && context.frequency.connected && !(timings && !timings->available)) {
        ImGui::Spacing();
        const std::string why = timings && !timings->driver.message.empty() ? tr(timings->driver.message.c_str()) : tr("The timing driver has not answered yet");
        ImGui::TextWrapped(tr("%s. Druta reads and writes timings through nvtune's kernel driver, nvtunedrv.sys."), why.c_str());
        ImGui::BeginDisabled(busy);
        if (ImGui::Button(tr_label("Start timing driver"))) out.commands.push_back(timing_command(Command::Operation::timings_start_driver));
        tooltip(tr("Starts the installed driver, or installs nvtunedrv.sys from the Druta folder and starts it. Windows must have test signing on and Memory integrity off."));
        ImGui::SameLine();
        if (ImGui::Button(tr_label("Choose driver file..."))) out.choose_driver = true;
        ImGui::EndDisabled();
        same_line_if_fits(ImGui::CalcTextSize(tr("Test signing setup...")).x + ImGui::GetStyle().FramePadding.x * 2);
        if (ImGui::Button(tr_label("Test signing setup..."))) out.test_signing_setup = true;
    }

    ImGui::Spacing();
    const auto blocked = timing_table_blocked(context);
    if (blocked.empty()) ImGui::TextColored(dim, "%s", tr("Type a new value, then Apply timings. Hover over a timing to see what it does."));
    else { ImGui::PushStyleColor(ImGuiCol_Text, blocked_generation ? dim : warn); ImGui::TextWrapped("%s", blocked.c_str()); ImGui::PopStyleColor(); }
    if (blocked_generation && !read) return out; // no values and nothing to change
    draw_table(state, data, blocked.empty() && !busy);
    ImGui::Spacing();

    const bool changes = blocked.empty() && !busy;
    const auto pending = state.edits.size();
    ImGui::BeginDisabled(!changes || !pending);
    const auto apply = tr("Apply timings") + (pending ? " (" + std::to_string(pending) + ")" : std::string()) + "###apply_timings";
    if (primary_button(apply.c_str(), ImVec2(u(170), 0), pending != 0)) {
        auto command = timing_command(Command::Operation::timings_apply);
        auto fields = std::make_shared<TimingEditorRequest>();
        fields->fields = state.edits;
        command.timing_editor = std::move(fields);
        out.commands.push_back(std::move(command));
        state.notice.clear();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!pending);
    if (ImGui::Button(tr_label("Discard changes"))) state.edits.clear();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!changes || !timings->undo_available);
    if (ImGui::Button(tr_label("Undo"))) { out.commands.push_back(timing_command(Command::Operation::timings_undo)); state.notice.clear(); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!changes || timings->initial.empty());
    if (ImGui::Button(tr_label("Restore stock"))) {
        out.commands.push_back(timing_command(Command::Operation::timings_restore_initial));
        state.edits.clear(); state.notice.clear();
    }
    ImGui::EndDisabled();
    tooltip(tr("Writes back the stock timings: the values Druta first read at P0 since the PC started. They are only right if no other program had changed them before that."));
    same_line_if_fits(ImGui::CalcTextSize(tr("Refresh")).x + ImGui::GetStyle().FramePadding.x * 2);
    ImGui::BeginDisabled(busy || !ready || !context.frequency.connected);
    if (ImGui::Button(tr_label("Refresh"))) { out.commands.push_back(timing_command(Command::Operation::timings_read)); state.notice.clear(); }
    ImGui::EndDisabled();
    same_line_if_fits(ImGui::CalcTextSize(tr("Load...")).x + ImGui::GetStyle().FramePadding.x * 2);
    ImGui::BeginDisabled(busy || !read || blocked_generation);
    if (ImGui::Button(tr_label("Load..."))) out.load_profile = true;
    ImGui::EndDisabled();
    tooltip(tr("Loads a Druta or nvtune timing file into the table. Nothing is written until you apply it."));
    same_line_if_fits(ImGui::CalcTextSize(tr("Save...")).x + ImGui::GetStyle().FramePadding.x * 2);
    ImGui::BeginDisabled(busy || !read || !timings->snapshot.top_band);
    if (ImGui::Button(tr_label("Save..."))) out.save_profile = true;
    ImGui::EndDisabled();
    tooltip(tr("Saves the timings of the card at P0 together with the changes in the table."));

    bool keep = timings && timings->keep_applying;
    same_line_if_fits(ImGui::CalcTextSize(tr("Keep applying timings")).x + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::BeginDisabled(busy || !timings || (!keep && !changes));
    if (ImGui::Checkbox(tr_label("Keep applying timings"), &keep)) {
        auto command = timing_command(Command::Operation::timings_keep);
        command.enabled = keep;
        out.commands.push_back(std::move(command));
        state.notice.clear();
    }
    ImGui::EndDisabled();
    tooltip(tr("The driver loads its own timings whenever it changes the memory clock. With this on, Druta writes the timings you applied again as soon as the card is back at P0. It works while Monitoring is on and stops after repeated failures."));

    // One line that is always there, so nothing moves when a result arrives.
    const bool own = !state.notice.empty() && (!timings || state.notice_revision == timings->revision);
    std::string message = own ? state.notice : timings ? std::string(tr(timings->message.c_str())) : std::string();
    if (!own && read && !timings->read_error.empty()) {
        // What failed before stays readable; a success is old news.
        message = timings->message_ok || message.empty() ? std::string() : message + ". ";
        message += tr("Showing the last values read. ") + std::string(tr(timings->read_error.c_str()));
    }
    const bool ok = own ? state.notice_ok : timings && timings->read_error.empty() && timings->message_ok;
    ImGui::PushStyleColor(ImGuiCol_Text, ok ? good : warn);
    ImGui::TextWrapped("%s", message.empty() ? " " : message.c_str());
    ImGui::PopStyleColor();
    return out;
}
}
