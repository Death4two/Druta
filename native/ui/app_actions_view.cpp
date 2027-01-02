// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app_actions.h"
#include "classic_layout.h"
#include "app_version.h"
#include "profile_startup.h"
#include "ui_view.h"
#include "translations.h"
#include "theme.h"
#include "session.h"
#include "classic_section.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "implot.h"
#include <algorithm>
#include <cmath>
namespace druta::ui {
void queue_raised_limits_restore(ViewState& state){
    if(std::none_of(state.commands.begin(),state.commands.end(),[](const Command& c){return c.operation==Command::Operation::restore_raised_limits;})){
        Command c;c.operation=Command::Operation::restore_raised_limits;state.commands.push_back(std::move(c));
    }
}
// The button's restore has its result: 1.9.1 logs the note as its own untagged
// line after "[ok] headroom: ...", when a raise was taken off and the hold is
// still in force. The next completed action after the click is that restore,
// or the session refused it.
static void note_button_restore_result(ViewState& state){
    auto& a=state.app_actions;
    const auto pending=a.headroom_button_restore;
    if(!pending)return;
    const auto live=state.live;
    if(!live||live->generation!=pending->generation){a.headroom_button_restore.reset();return;}
    if(live->completed_actions<=pending->completed_actions)return;
    a.headroom_button_restore.reset();
    if(pending->raised&&live->last_action_operation==Command::Operation::restore_raised_limits&&live->last_action_ok
        &&live->data.tuning.owned&&!live->data.tuning.headroom){
        state.classic_log_lines.push_back({live->last_action_log_id,classic_raised_restored_under_hold_note,std::nullopt});
        if(state.classic_log_lines.size()>200)state.classic_log_lines.erase(state.classic_log_lines.begin());
    }
}
void hold_headroom_changed(ViewState& state){
    auto& a=state.app_actions;
    const auto live=state.live;
    // 1.9.1 headroom_changed: turning the setting off puts the raised limits
    // back, ungated. Classic only: Focused keeps its own behaviour.
    if(!a.headroom_setting_seen)a.headroom_setting_seen=state.hold_headroom;
    else if(*a.headroom_setting_seen!=state.hold_headroom){
        a.headroom_setting_seen=state.hold_headroom;a.headroom_restore_owed.reset();
        if(!state.hold_headroom&&state.presentation==Presentation::classic&&!state.preview&&live)a.headroom_restore_owed=live->generation;
    }
    if(!a.headroom_restore_owed)return;
    if(state.hold_headroom||state.preview||!live||live->generation!=*a.headroom_restore_owed){a.headroom_restore_owed.reset();return;}
    // 1.9.1 has no busy state; the session would refuse the restore while
    // another command runs, so it goes once that command has ended.
    if(live->busy||live->opening)return;
    a.headroom_restore_owed.reset();
    if(live->data.tuning.headroom)queue_raised_limits_restore(state);
}
namespace {
void capture_report(ViewState& state) {
    if(state.live)state.app_actions.report=selected_device_report(*state.live);
}
}
constexpr char monitoring_hint[]="On by default. Off stops the regular reading of clocks, voltages, temperatures and power in the whole app, for example during a benchmark. The window stays open and settings can still be changed.";
void draw_monitoring_checkbox(ViewState& state){
    gate_switch(tr("Monitoring"),&state.monitoring);
    if(ImGui::IsItemHovered()){ImGui::BeginTooltip();ImGui::PushTextWrapPos(420);
        ImGui::TextUnformatted(tr(monitoring_hint));ImGui::PopTextWrapPos();ImGui::EndTooltip();}
}
void draw_device_restart_button(ViewState& state){
    std::string why;const auto target=state.live?restart_device_target(*state.live,why,state.app_actions.administrator):std::optional<AppTarget>{};
    ImGui::BeginDisabled(!target||bool(state.select_slot)||state.app_actions.recovery_preparing);
    if(tones.neon){
        const bool classic=state.presentation==Presentation::classic;
        push_outlined_button({1,0.42f,0.45f,1});
        if(ImGui::Button(tr(classic?classic_panic_label:"Panic / restart GPU"),classic?ImVec2(-1,classic_px(52)):ImVec2(0,0)))state.app_actions.restart_device=target;
        pop_outlined_button();
    }else if(state.presentation==Presentation::classic){
        // Released 1.9.1 panic_pnp_reset: fills the header's recovery column, 52 px tall, own theme.
        const auto rgb=[](int r,int g,int b){return ImVec4(r/255.0f,g/255.0f,b/255.0f,1);};
        ImGui::PushStyleColor(ImGuiCol_Button,rgb(150,28,32));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,rgb(190,43,48));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,rgb(222,58,63));
        ImGui::PushStyleColor(ImGuiCol_Text,rgb(255,236,236));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,classic_px(4));
        if(ImGui::Button(tr(classic_panic_label),ImVec2(-1,classic_px(52))))state.app_actions.restart_device=target;
        ImGui::PopStyleVar();ImGui::PopStyleColor(4);
    }else{
        ImGui::PushStyleColor(ImGuiCol_Button,ImVec4(0.55f,0.08f,0.08f,1));
        if(ImGui::Button(tr("Panic / restart GPU")))state.app_actions.restart_device=target;
        ImGui::PopStyleColor();
    }
    ImGui::EndDisabled();
    if(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)){ImGui::BeginTooltip();ImGui::PushTextWrapPos(420);
        ImGui::TextWrapped("%s",why.empty()?tr("Closes Druta, restarts only the selected GPU through Windows PnP, then opens a fresh session. No tuning settings are reapplied."):why.c_str());
        ImGui::PopTextWrapPos();ImGui::EndTooltip();}
}
namespace {
const ImVec4& classic_accent=classic_accent_text;
const ImVec4& classic_dim=classic_dim_text;
const ImVec4 classic_warn{1,203/255.0f,71/255.0f,1};
void classic_menu_hint(const char* text){
    if(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)){ImGui::BeginTooltip();ImGui::PushTextWrapPos(classic_px(420));
        ImGui::TextUnformatted(text);ImGui::PopTextWrapPos();ImGui::EndTooltip();}
}
// The native refresh and monitoring controls share the File menu with Exit.
void classic_file_menu(ViewState& state){
    auto& actions=state.app_actions;
    if(!ImGui::BeginMenu(tr("File")))return;
    ImGui::MenuItem(tr("Always refresh"),nullptr,&state.always_refresh);
    classic_menu_hint(tr("Off by default. Keep rendering and telemetry running when minimized. Has no effect while Monitoring is off."));
    ImGui::MenuItem(tr("Monitoring"),nullptr,&state.monitoring);
    classic_menu_hint(tr(monitoring_hint));
    ImGui::Separator();
    if(!state.preview&&!actions.administrator && ImGui::MenuItem(tr("Restart as administrator")))actions.elevation_requested=true;
    if(!state.preview&&!actions.administrator)
        classic_menu_hint(tr("Request Windows administrator approval, then reopen this GPU in an elevated Druta process."));
    if(ImGui::MenuItem(tr("Exit")))actions.exit_requested=true;
    ImGui::EndMenu();
}
void request_startup(ViewState& state, bool on) {
    state.startup_profile_request = on;
    state.startup_profile_status.clear();
    // Otherwise the next load would turn it on again.
    if (!on && state.appearance.startup_follow_last) { state.appearance.startup_follow_last = false; state.appearance.changed = true; }
}
void set_startup_follow(ViewState& state, bool on) {
    state.appearance.startup_follow_last = on;
    state.appearance.changed = true;
    state.startup_profile_status.clear();
    if (!on) return;
    if (state.classic_profile_bar.apply == ViewState::ClassicProfileBar::ApplyState::applied && follow_startup_profile(state)) return;
    state.startup_profile_status = tr("The next slot that you load or save will start with Windows.");
}
void classic_profile_actions(ViewState& state){
    const auto snapshot=state.live;
    const bool radeon=snapshot&&snapshot->data.radeon; // the catalog, its history and the rail profiles are for NVIDIA cards
    const bool ready=!state.preview&&snapshot&&snapshot->data.connected&&!snapshot->busy&&!snapshot->opening;
    if(ImGui::MenuItem(tr("Save profile..."),nullptr,false,ready))state.save_profile_requested=true;
    classic_menu_hint(tr("Capture current requests to a file you select. Saving does not apply tuning."));
    if(ImGui::MenuItem(tr("Load profile..."),nullptr,false,ready&&state.controls_unlocked))state.load_profile_requested=true;
    classic_menu_hint(tr("Select a saved profile to apply explicitly in this session. Unlock tuning controls first."));
    if (ImGui::MenuItem(tr("Start with the last loaded slot"), nullptr, state.appearance.startup_follow_last, ready && state.controls_unlocked))
        set_startup_follow(state, !state.appearance.startup_follow_last);
    classic_menu_hint(tr("Druta starts with Windows in the notification area and loads the slot that you loaded or saved last. Each new load changes it."));
    if (!state.startup_profile_id.empty()) {
        if (ImGui::MenuItem(tr("Disable startup profile"), nullptr, false, !state.startup_profile_request.has_value()))
            request_startup(state, false);
        classic_menu_hint(tr("Stop applying the configured profile at sign-in"));
    }
    ImGui::Separator();
    const bool metadata=snapshot&&snapshot->data.undo_metadata_only;
    const bool undo=!state.preview&&snapshot&&snapshot->data.undo_available&&(state.controls_unlocked||metadata)
        &&(snapshot->data.connected||metadata)&&!snapshot->busy&&!snapshot->opening;
    if(ImGui::MenuItem(metadata?tr("Undo label update"):tr("Undo last write"),nullptr,false,undo))
        state.commands.push_back({Command::Operation::undo,ControlId::memory,0});
    if(snapshot&&!snapshot->data.undo_label.empty())classic_menu_hint(snapshot->data.undo_label.c_str());
    // 1.9.1 adds "It is a write itself, so it takes one too." Native Undo takes
    // no snapshot of its own (it consumes the entry), so that line is not ported.
    ImGui::TextColored(classic_dim,tr("restores the snapshot taken automatically\nimmediately before the most recent write."));
    ImGui::Separator();
    if(radeon)return;
    if(ImGui::MenuItem(tr("Profile catalog...")))state.profile_catalog_view.open=true;
    ImGui::BeginDisabled(state.preview||!snapshot);
    if(ImGui::MenuItem(tr("Undo from history..."))){
        state.profile_catalog_view.open=true;
        state.profile_catalog_intents.push_back({ProfileCatalogIntent::Operation::stage_newest_history,{},{},{}});
    }
    if(ImGui::MenuItem(tr("Rail / power profiles...")))state.scoped_profile_view.open=true;
    ImGui::EndDisabled();
}
// Released 1.9.1 Device menu order and wording. The native-only Save device
// report and timings page entries sit beside their 1.9.1 neighbours.
void classic_device_menu(ViewState& state){
    auto& actions=state.app_actions;
    const auto snapshot=state.live;
    if(ImGui::BeginMenu(tr("Open a second window on"))){
        if(!snapshot||snapshot->devices.empty())ImGui::TextColored(ImVec4(1,92/255.0f,92/255.0f,1),tr("no GPU enumerated"));
        else for(const auto& device:snapshot->devices){
            // 1.9.1 opens a second window on any listed card. The selected card
            // goes with its verified session identity, another card with its
            // enumerated slot and UUID; the child refuses an adapter whose UUID differs.
            std::string why;const auto target=second_window_card_target(*snapshot,device.slot,why);
            ImGui::BeginDisabled(!target||bool(state.select_slot));
            if(ImGui::MenuItem((device.name+"   "+device.slot).c_str()))actions.second_window=target;
            ImGui::EndDisabled();
            if(!target&&!why.empty())classic_menu_hint(why.c_str());
        }
        ImGui::TextColored(classic_dim,tr("for watching both at once, or holding\na lock on one while tuning the other"));
        ImGui::EndMenu();
    }
    ImGui::Separator();
    ImGui::BeginDisabled(!snapshot||bool(state.select_slot));
    if(ImGui::MenuItem(tr("Device report..."))){capture_report(state);actions.report_open=true;}
    // 1.9.1 copy_device_report confirms the copy in the log, not in a window.
    if(ImGui::MenuItem(tr("Copy device report"))){
        capture_report(state);ImGui::SetClipboardText(actions.report->text.c_str());
        state.classic_log_lines.push_back({snapshot->log.empty()?0:snapshot->log.back().id,tr("device report copied to clipboard"),true});
        if(state.classic_log_lines.size()>200)state.classic_log_lines.erase(state.classic_log_lines.begin());
    }
    if(ImGui::MenuItem(tr("Save device report..."))){capture_report(state);actions.save_report_requested=true;}
    if(ImGui::MenuItem(tr("Create GitHub bug report ZIP...")))actions.save_bug_report_requested=true;
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!snapshot||snapshot->opening||snapshot->busy||bool(state.select_slot));
    if(ImGui::MenuItem(tr("Refresh capabilities")))state.capability_refresh_requested=true;
    ImGui::EndDisabled();
    std::string why;const auto restart=snapshot?restart_device_target(*snapshot,why,actions.administrator):std::optional<AppTarget>{};
    ImGui::BeginDisabled(!restart||bool(state.select_slot)||actions.recovery_preparing);
    if(ImGui::MenuItem(tr("Restart GPU device (PnP)...")))actions.restart_device=restart;
    ImGui::EndDisabled();
    ImGui::Separator();
    if(ImGui::MenuItem(tr("Enable test signing...")))state.test_signing_requested=true;
    if(ImGui::MenuItem(tr("Memory timings"))){
        state.page=Page::timings;
        if(state.classic_floating[3])state.classic_float_focus[3]=true;
    }
    ImGui::Separator();
    if(ImGui::MenuItem(tr("Shunt mod (corrected power)...")))state.shunt.open=true;
}
// Released 1.9.1 Clocks menu: Limited de-flatten and the voltage-limit
// headroom setting inline, then the native lock and policy windows.
void classic_clocks_body(ViewState& state){
    const bool curve=!state.preview&&state.live&&!state.live->data.curve.empty();
    if(curve){
        ImGui::TextColored(classic_accent,tr("LIMITED DE-FLATTEN"));
        ImGui::TextColored(classic_dim,tr("Makes only the cap point the unique top; leaves\nthe rest of the band alone. Niche - the V/F tab's\n'De-flatten' rebuilds the whole band and is the\none to reach for first."));
        ImGui::BeginDisabled(!state.limited_deflatten_ready);
        if(ImGui::Button(tr("Limited de-flatten \xE2\x89\xA4 cap"),ImVec2(classic_px(230),0))){
            state.limited_deflatten_requested=true;ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        classic_menu_hint(tr("Stages a plan in the V/F editor; nothing is written until Apply."));
        ImGui::Separator();
        ImGui::TextColored(classic_accent,tr("VOLTAGE-LIMIT HEADROOM"));
        // The core's generation answer: false hides the setting, unset is "try again".
        const auto architecture=state.live->data.hold_headroom_architecture;
        if(architecture&&!*architecture){
            ImGui::TextColored(classic_dim,tr("Not available: Druta cannot change this GPU\ngeneration's voltage limits. On Turing and newer\nthe clock check in the log still reports a card\nrunning below the clock it shows."));
            ImGui::Separator();
        }else{
            if(!architecture)ImGui::TextColored(classic_warn,tr("GPU architecture not read yet - headroom is\ntried again at the next hold."));
            if(ImGui::Checkbox(tr("Keep headroom above a held point (strongly recommended)"),&state.hold_headroom))hold_headroom_changed(state);
            ImGui::SetNextItemWidth(classic_px(130));
            // 1.9.1 min/max_clamped on entry: the field returns true when it is left or stepped.
            if(ImGui::InputDouble(tr("margin mV"),&state.headroom_margin_mv,classic_headroom_min_margin_mv,0,"%.2f"))
                state.headroom_margin_mv=clamp_headroom_margin_mv(state.headroom_margin_mv);
            ImGui::TextColored(classic_dim,tr("While Ctrl+H or Max it holds a point, the voltage\n"
                "limits are raised to the held voltage + margin, so\n"
                "the hold is not sitting on the ceiling. A point held\n"
                "ON the ceiling runs slower than the clock it shows.\n"
                "The held point's voltage stays the same; the rail\n"
                "may run up to the margin higher (one TITAN RTX ran\n"
                "its rail up to 18.75 mV higher, one RTX 3070 Ti the\n"
                "full 25 mV). The limits go back when the hold ends.\n"
                "A point ABOVE the ceiling gets no raise (the card\n"
                "would climb past the ceiling you set, by more than\n"
                "the margin) - you get a warning instead.\n"
                "Where the card reports a live rail voltage it is\n"
                "watched: above the raised ceiling (beyond this\n"
                "card's own reading offset), the raise is undone.\n"
                "25 mV is a fixed margin for all cards, not\n"
                "tuned per card or generation. On one TITAN RTX and\n"
                "one RTX 3070 Ti it removed the loss."));
            // A Dear PyGui button leaves its menu open; the result goes to the log.
            // Disabled while a command runs or the GPU opens, where the session
            // would refuse it, as every native write control is.
            ImGui::BeginDisabled(state.live->busy||state.live->opening);
            if(ImGui::Button(tr("Restore raised limits now"),ImVec2(classic_px(230),0))){
                queue_raised_limits_restore(state);
                const auto& live=*state.live;
                state.app_actions.headroom_button_restore=AppActionsState::HeadroomButtonRestore{live.generation,live.completed_actions,live.data.tuning.headroom};
            }
            ImGui::EndDisabled();
            ImGui::Separator();
        }
    }
    if(!state.preview&&state.live){
        queue_frequency_lock_intents(state,draw_frequency_lock_menu(state.frequency_view,state.live->data.frequency,
            frequency_lock_context(state),std::max<int64_t>(1,std::llround(state.live->data.curve_step_khz/1000.0)),curve,state.live->data.curve_step_khz));
        // 1.9.1's Clocks > Release drops a V/F point hold too. The native Release
        // above names only the clock request, so the hold the gate row no longer
        // shows keeps its own release here, beside Ctrl+H and Reset.
        const auto& live=*state.live;
        if(live.data.tuning.maintenance_needed()){
            const bool queued=std::any_of(state.commands.begin(),state.commands.end(),[](const Command& c){
                return c.operation==Command::Operation::hold_curve_point||c.operation==Command::Operation::hold_max_point||c.operation==Command::Operation::release_hold;});
            ImGui::BeginDisabled(live.busy||queued);
            if(ImGui::Button(tr("Release hold (Ctrl+H)"),ImVec2(classic_px(230),0))){
                Command c;c.operation=Command::Operation::release_hold;state.commands.push_back(std::move(c));
            }
            ImGui::EndDisabled();
            classic_menu_hint(tr("Release this session's V/F point hold and take its headroom raise off."));
        }
        ImGui::Separator();
    }
}

const ProfileLibraryEntry* named_profile(const ViewState& state, const std::string& id) {
    if (id.empty()) return nullptr;
    const auto& library = state.profile_catalog_view.library;
    const auto entry = std::find_if(library.begin(), library.end(), [&](const auto& item) {
        return !item.autosave && item.id == id;
    });
    return entry == library.end() ? nullptr : &*entry;
}

const ProfileLibraryEntry* native_profile_with_stem(const ViewState& state, const std::string& stem) {
    const auto& library = state.profile_catalog_view.library;
    const auto entry = std::find_if(library.begin(), library.end(), [&](const auto& item) {
        return item.source == "Native" && ImStricmp(item.name.c_str(), stem.c_str()) == 0;
    });
    return entry == library.end() ? nullptr : &*entry;
}

bool same_capture_gpu(const ProfileLibraryEntry& entry, const SessionSnapshot& live) {
    return entry.document && entry.error.empty() && entry.description.valid &&
        same_card(entry.description, live.data.identity.uuid, live.selected_slot);
}

// A used slot keeps the name of its profile. Only that profile is replaced: another one with the same name keeps its file.
void save_to_slot(ViewState& state, std::size_t slot) {
    auto& draft = state.toolbar_save_draft;
    ViewState::ToolbarSaveRequest request;
    request.generation = draft.generation;
    request.slot = slot;
    request.expected_slot_id = state.quick_profiles.ids[slot];
    const auto* held = named_profile(state, request.expected_slot_id);
    if (held && (held->source != "Native" || !same_capture_gpu(*held, *state.live))) held = nullptr;
    std::string name = held ? held->name : "Profile " + std::to_string(slot + 1);
    if (held && capture_scope(held->description.scope) == request.scope) {
        request.replace_id = held->id;
        request.replace_document = held->document;
    } else {
        // A file name keeps 100 characters; the number has to fit into them.
        const auto base = profile_library_named_stem(name).substr(0, 88);
        for (unsigned suffix = 2; native_profile_with_stem(state, profile_library_named_stem(name)); ++suffix)
            name = base + "-" + std::to_string(suffix);
    }
    request.name = std::move(name);
    state.toolbar_save_request = std::move(request);
    draft = {};
}
}
bool follow_startup_profile(ViewState& state) {
    const auto& selected = state.classic_profile_bar.selected;
    const auto& slots = state.quick_profiles.ids;
    if (!state.appearance.startup_follow_last || !state.controls_unlocked || !selected || std::find(slots.begin(), slots.end(), selected->id) == slots.end()) return false;
    state.startup_profile_request = true;
    return true;
}
void draw_classic_profile_bar(ViewState& state, float end_width, const std::function<void()>& draw_end) {
    const bool radeon = state.live && state.live->data.radeon;
    auto& catalog = state.profile_catalog_view;
    auto& bar = state.classic_profile_bar;
    using ApplyState = ViewState::ClassicProfileBar::ApplyState;
    const auto& live = state.live;
    if (bar.selected && (!live || bar.selected->generation != live->generation)) bar = {};
    const bool connected = !state.preview && live && live->data.connected;
    const bool ready = connected && !live->busy && !live->opening && !state.select_slot
        && bar.apply != ApplyState::running;
    const bool can_save = ready && !state.toolbar_save_pending && !state.toolbar_save_request &&
        !state.quick_profile_assignment;
    // After Save the next click on 1-5 chooses where it goes.
    auto& save_draft = state.toolbar_save_draft;
    if (save_draft.picking && (!connected || save_draft.generation != live->generation || state.select_slot ||
        (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))))
        save_draft = {};
    const bool picking = save_draft.picking;
    const auto refresh_library = [&] {
        if (catalog.library_loading) return;
        catalog.library_loading = true;
        state.profile_catalog_intents.push_back({ProfileCatalogIntent::Operation::refresh_library});
    };
    if (connected && !state.quick_library_requested) {
        state.quick_library_requested = true;
        refresh_library();
    }

    const auto& slots = state.quick_profiles.ids;
    const auto find_profile = [&](const std::string& id) -> const ProfileLibraryEntry* {
        return named_profile(state, id);
    };
    const auto selectable = [](const ProfileLibraryEntry* entry) {
        return entry && entry->document && entry->error.empty() && entry->description.valid;
    };
    // A slot counts as empty while its file is missing or holds another card's profile.
    const auto slot_profile = [&](std::size_t slot) -> const ProfileLibraryEntry* {
        const auto* entry = find_profile(slots[slot]);
        return entry && live && same_capture_gpu(*entry, *live) ? entry : nullptr;
    };
    const auto other_card = [&](const ProfileLibraryEntry& entry) {
        return selectable(&entry) && live && !same_card(entry.description, live->data.identity.uuid, live->selected_slot);
    };
    const auto metadata_only = [](const ProfileLibraryEntry& entry) {
        return entry.description.targets.size() == 1 && entry.description.targets.front() == "annotation:power";
    };
    const auto select = [&](const ProfileLibraryEntry& entry) {
        bar.selected = ViewState::ClassicProfileBar::Selection{
            live->generation, entry.id, entry.name, *entry.document, metadata_only(entry)};
        bar.apply = ApplyState::idle;
        bar.status.clear();
    };
    const auto apply = [&] {
        const auto& selected = *bar.selected;
        state.profile_catalog_intents.push_back({
            ProfileCatalogIntent::Operation::apply, {}, selected.document, {}, selected.generation});
        bar.apply = ApplyState::running;
        bar.status.clear();
    };
    const auto profile_hint = [&](const ProfileLibraryEntry* entry) {
        if (!entry) return tr("The saved profile is unavailable");
        if (selectable(entry)) return entry->source.c_str();
        if (!entry->error.empty()) return entry->error.c_str();
        return !entry->description.error.empty() ? entry->description.error.c_str() : tr("Unreadable profile");
    };

    const float line_start = ImGui::GetCursorPosX(), available_line = ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(classic_accent, tr("Profile"));
    ImGui::SameLine();
    const auto& style = ImGui::GetStyle();
    const char* actions = tr("Profile actions");
    const char* startup = tr("Apply on startup");
    const float spacing = style.ItemSpacing.x;
    const float apply_width = ImGui::CalcTextSize(tr("Apply")).x + 2 * style.FramePadding.x;
    const char* save = tr("Save...");
    const float save_width = ImGui::CalcTextSize(save).x + 2 * style.FramePadding.x;
    const float actions_width = ImGui::CalcTextSize(actions).x + 2 * style.FramePadding.x;
    const float expert_width = radeon ? 0 : expert_button_width(); // those profiles are for NVIDIA cards
    const float startup_width = ImGui::CalcTextSize(startup).x + gate_switch_width() + style.ItemInnerSpacing.x;
    const float slot_width = std::max(classic_px(28), ImGui::CalcTextSize("5").x + 2 * style.FramePadding.x);
    const float quick_space = static_cast<float>(slots.size()) * (slot_width + spacing);
    const float actions_space = apply_width + save_width + actions_width + 3 * spacing;
    const float available = ImGui::GetContentRegionAvail().x;
    const float minimum_combo = classic_px(160);
    // The controls at the end of the line leave room for the result of Apply, so that they never move.
    float result_width = classic_px(84);
    for (const char* text : {tr("Applying..."), tr("Applied"), tr("Apply failed")}) result_width = std::max(result_width, ImGui::CalcTextSize(text).x);
    const float end_space = draw_end ? spacing + result_width + spacing + end_width : 0;
    bool end_fits = false;
    float reserved = 0;
    for (float group : {quick_space, actions_space, radeon ? 0 : expert_width + spacing, startup_width + spacing, end_space}) {
        if (available - reserved < minimum_combo + group) { end_fits = false; break; }
        reserved += group; end_fits = true;
    }
    const auto same_line_if_fits = [&](float width) {
        const float line_end = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        if (ImGui::GetItemRectMax().x + spacing + width <= line_end) ImGui::SameLine();
    };
    const bool inline_quick = available >= minimum_combo + quick_space;
    ImGui::SetNextItemWidth(std::max(1.0f, std::min(classic_px(410), available - reserved)));
    ImGui::BeginDisabled(!ready);
    if (ImGui::BeginCombo("##classic-profile", bar.selected ? bar.selected->name.c_str() : tr("Select saved profile"),
                          ImGuiComboFlags_HeightLarge)) {
        if (ImGui::IsWindowAppearing()) refresh_library();
        if (catalog.library_loading) ImGui::TextDisabled(tr("Reading saved profiles..."));
        else {
            ImGui::TextColored(classic_accent, tr("Quick slots"));
            for (std::size_t i = 0; i < slots.size(); ++i) {
                const auto* entry = slot_profile(i);
                const auto number = std::to_string(i + 1);
                ImGui::PushID(number.c_str());
                const auto label = number + "  " + (entry ? entry->name : tr("Empty"));
                const char* assignment = !entry ? tr("Assign") : tr("Change");
                const float assignment_width = ImGui::CalcTextSize(assignment).x + 2 * style.FramePadding.x;
                const float row_width = std::max(1.0f, ImGui::GetContentRegionAvail().x - assignment_width - spacing);
                ImGui::AlignTextToFramePadding();
                ImGui::BeginDisabled(!selectable(entry));
                if (ImGui::Selectable(label.c_str(), entry && bar.selected && bar.selected->id == entry->id, 0, {row_width, 0}))
                    select(*entry);
                ImGui::EndDisabled();
                classic_menu_hint(entry ? profile_hint(entry) : tr("Assign a saved profile to this quick slot"));
                ImGui::SameLine();
                ImGui::BeginDisabled(state.quick_profile_assignment.has_value());
                if (ImGui::Button(assignment)) ImGui::OpenPopup("##assign-quick-slot");
                if (ImGui::BeginPopup("##assign-quick-slot")) {
                    bool found = false;
                    for (const auto& choice : catalog.library) {
                        if (choice.autosave || !selectable(&choice) || other_card(choice)) continue;
                        found = true;
                        const auto existing = std::find(slots.begin(), slots.end(), choice.id);
                        const bool swap = existing != slots.end() && existing != slots.begin() + i;
                        const auto name = swap
                            ? choice.name + tr("  (slot ") + std::to_string(existing - slots.begin() + 1) + ")"
                            : choice.name;
                        ImGui::PushID(choice.id.c_str());
                        if (ImGui::MenuItem(name.c_str(), nullptr, choice.id == slots[i])) {
                            state.quick_profile_assignment.emplace(i, choice.id);
                            state.quick_profile_status.clear();
                        }
                        if (swap) classic_menu_hint(tr("Swap this quick slot with the indicated slot"));
                        ImGui::PopID();
                    }
                    if (!found) ImGui::TextDisabled(tr("No selectable profiles"));
                    ImGui::EndPopup();
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::Separator();
            bool has_profiles = false;
            for (const auto& entry : catalog.library) {
                if (entry.autosave || other_card(entry)) continue;
                has_profiles = true;
                if (std::find(slots.begin(), slots.end(), entry.id) != slots.end()) continue;
                ImGui::PushID(entry.id.c_str());
                ImGui::BeginDisabled(!selectable(&entry));
                if (ImGui::Selectable(entry.name.c_str(), bar.selected && bar.selected->id == entry.id)) select(entry);
                ImGui::EndDisabled();
                classic_menu_hint(profile_hint(&entry));
                ImGui::PopID();
            }
            if (!has_profiles) ImGui::TextDisabled(tr("No saved profiles"));
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    // During a V/F hold, a profile with a target that can move the held point waits for its release.
    const char* hold = live ? hold_write_blocker(live->data.tuning) : nullptr;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (i || inline_quick) same_line_if_fits(slot_width);
        const auto* entry = slot_profile(i);
        const bool usable = entry && !catalog.library_loading;
        const bool chosen = entry && bar.selected && bar.selected->id == entry->id;
        const auto label = std::to_string(i + 1) + "##classic-profile-quick";
        if (picking) {
            const auto& accent = classic_accent;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(accent.x, accent.y, accent.z, 0.45f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(accent.x, accent.y, accent.z, 0.75f));
            ImGui::PushStyleColor(ImGuiCol_Border, accent);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.0f, classic_px(1.5f)));
            ImGui::BeginDisabled(!can_save || catalog.library_loading);
            if (ImGui::Button(label.c_str(), {slot_width, 0})) save_to_slot(state, i);
            ImGui::EndDisabled();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
            classic_menu_hint(entry ? (tr("Replace ") + entry->name).c_str() : tr("Save here"));
            continue;
        }
        // A click only selects; Apply loads the profile. Only an empty slot is grey.
        if (entry) ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
        if (chosen) {
            ImGui::PushStyleColor(ImGuiCol_Border, classic_accent);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.0f, classic_px(1.5f)));
        }
        ImGui::BeginDisabled(!usable || !ready);
        if (ImGui::Button(label.c_str(), {slot_width, 0})) select(*entry);
        ImGui::EndDisabled();
        if (chosen) { ImGui::PopStyleVar(); ImGui::PopStyleColor(); }
        if (entry) ImGui::PopStyleVar();
        const std::string detail = !entry ? tr("Empty. Use Save... to fill it") : !usable ? tr("Reading saved profiles...")
            : entry->name + ". " + tr("Click Apply to load it.");
        classic_menu_hint(detail.c_str());
    }

    same_line_if_fits(apply_width + save_width + spacing);
    const bool apply_allowed = bar.selected && (state.controls_unlocked || bar.selected->metadata_only);
    const bool apply_held = hold && bar.selected && !bar.selected->metadata_only
        && !hold_compatible_targets(inspect_profile(bar.selected->document).targets);
    ImGui::BeginDisabled(!ready || !apply_allowed || apply_held || bar.apply == ApplyState::running);
    if (primary_button(tr_label("Apply##classic-profile-apply"), {0, 0}, bar.selected.has_value())) apply();
    ImGui::EndDisabled();
    classic_menu_hint(!bar.selected ? tr("Select a saved profile") : !apply_allowed ? tr("Unlock controls to apply this profile")
        : apply_held ? hold : tr("Check and apply the selected profile to this GPU"));
    same_line_if_fits(save_width);
    ImGui::BeginDisabled(!can_save);
    if (ImGui::Button(tr_label("Save...##classic-profile-save"))) {
        save_draft = {live->generation, true};
        state.toolbar_save_status.clear();
    }
    ImGui::EndDisabled();
    classic_menu_hint(tr("Save the current GPU settings to one of the slots 1-5"));
    same_line_if_fits(actions_width);
    if (ImGui::Button(actions)) ImGui::OpenPopup("##classic-profile-actions");
    if (ImGui::BeginPopup("##classic-profile-actions")) {
        classic_profile_actions(state);
        ImGui::EndPopup();
    }

    if (!radeon) {
        same_line_if_fits(expert_width);
        draw_expert_button(state);
    }
    same_line_if_fits(startup_width);
    const bool has_identity = live && live->data.identity.uuid[0] && !live->selected_slot.empty();
    const auto* startup_entry = bar.selected ? find_profile(bar.selected->id) : nullptr;
    const bool startup_selected = has_identity && bar.selected && !state.startup_profile_id.empty()
        && state.startup_profile_id == bar.selected->id && state.startup_profile_uuid == live->data.identity.uuid;
    std::string startup_reason;
    if (!startup_selected) {
        if (!has_identity) startup_reason = tr("The selected GPU identity is unavailable");
        else if (!selectable(startup_entry)) startup_reason = tr("Select an available named profile");
        else if (!apply_allowed) startup_reason = tr("Unlock controls to enable startup for this profile");
        else startup_reason = startup_profile_reason(startup_entry->description, live->data.identity.uuid, live->selected_slot);
    }
    bool startup_enabled = state.startup_profile_request.value_or(startup_selected);
    ImGui::BeginDisabled(!ready || bar.apply == ApplyState::running || !startup_reason.empty()
        || state.startup_profile_request.has_value());
    if (gate_switch(startup, &startup_enabled)) {
        request_startup(state, startup_enabled);
    }
    ImGui::EndDisabled();
    classic_menu_hint(startup_reason.empty()
        ? tr("Apply this saved profile automatically at sign-in on the selected GPU") : startup_reason.c_str());

    if (bar.apply != ApplyState::idle) {
        same_line_if_fits(result_width);
        ImGui::AlignTextToFramePadding();
        if (bar.apply == ApplyState::running) ImGui::TextDisabled(tr("Applying..."));
        else if (bar.apply == ApplyState::applied) ImGui::TextColored(classic_accent, tr("Applied"));
        else ImGui::TextColored(classic_warn, tr("Apply failed"));
        classic_menu_hint(bar.status.c_str());
    }
    if (draw_end) {
        if (end_fits) ImGui::SameLine(line_start + available_line - end_width);
        draw_end();
    }
    if (picking && save_draft.picking) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(classic_accent, "%s", tr("Click 1-5 to choose where to save the profile."));
        ImGui::SameLine();
        if (ImGui::Button(tr_label("Cancel##classic-profile-pick"))) save_draft = {};
    }
    if (bar.apply == ApplyState::failed && !bar.status.empty()) ImGui::TextWrapped("%s", bar.status.c_str());
    if (!state.quick_profile_status.empty()) ImGui::TextWrapped("%s", state.quick_profile_status.c_str());
    if (!state.toolbar_save_status.empty()) ImGui::TextWrapped("%s", state.toolbar_save_status.c_str());
    if (!state.startup_profile_status.empty()) ImGui::TextWrapped("%s", state.startup_profile_status.c_str());
}

void draw_app_actions_menu(ViewState& state) {
    // Each frame, whether or not the bar draws: the Clocks menu's headroom
    // restore and its note follow the setting and the session.
    note_button_restore_result(state);hold_headroom_changed(state);
    if(!ImGui::BeginMenuBar())return;
    auto& actions=state.app_actions;
    const bool classic=state.presentation==Presentation::classic;
    if(classic)classic_file_menu(state);
    else if(ImGui::BeginMenu(tr("File"))) {
        if(!(state.live&&state.live->data.radeon)) { // for NVIDIA cards
        ImGui::BeginDisabled(state.preview || !state.live);
        if(ImGui::MenuItem(tr("Profile catalog...")))state.profile_catalog_view.open=true;
        if(ImGui::MenuItem(tr("Undo from history..."))){
            state.profile_catalog_view.open=true;
            state.profile_catalog_intents.push_back({ProfileCatalogIntent::Operation::stage_newest_history,{},{},{}});
        }
        if(ImGui::MenuItem(tr("Rail / power profiles...")))state.scoped_profile_view.open=true;
        ImGui::EndDisabled();
        ImGui::Separator();
        }
        if(!state.preview&&!actions.administrator && ImGui::MenuItem(tr("Restart as administrator")))actions.elevation_requested=true;
        if(ImGui::MenuItem(tr("Exit")))actions.exit_requested=true;
        ImGui::EndMenu();
    }
    if(classic){
        if(ImGui::BeginMenu(tr("Device"))){classic_device_menu(state);ImGui::EndMenu();}
    }
    else if(ImGui::BeginMenu(tr("Device"))) {
        ImGui::BeginDisabled(!state.live || bool(state.select_slot));
        if(ImGui::MenuItem(tr("Device report..."))){capture_report(state);actions.report_open=true;}
        if(ImGui::MenuItem(tr("Copy device report"))){capture_report(state);ImGui::SetClipboardText(actions.report->text.c_str());actions.status=tr("Selected-device report copied.");}
        if(ImGui::MenuItem(tr("Save device report..."))){capture_report(state);actions.save_report_requested=true;}
        if(ImGui::MenuItem(tr("Create GitHub bug report ZIP...")))actions.save_bug_report_requested=true;
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!state.live || state.live->opening || state.live->busy || bool(state.select_slot));
        if(ImGui::MenuItem(tr("Refresh capabilities")))state.capability_refresh_requested=true;
        ImGui::EndDisabled();
        std::string why;const auto target=state.live?second_window_target(*state.live,why):std::optional<AppTarget>{};
        ImGui::BeginDisabled(!target || bool(state.select_slot));
        if(ImGui::MenuItem(tr("Open selected GPU in a second window")))actions.second_window=target;
        ImGui::EndDisabled();
        if(!target && !why.empty())ImGui::TextDisabled("%s",why.c_str());
        ImGui::Separator();
        if(ImGui::MenuItem(tr("Memory timings"))) {
            state.page=Page::timings;
            if(state.classic_floating[3])state.classic_float_focus[3]=true;
        }
        if(ImGui::MenuItem(tr("Test-signing setup...")))state.test_signing_requested=true;
        if(ImGui::MenuItem(tr("Shunt mod (corrected power)...")))state.shunt.open=true;
        const auto restart=state.live?restart_device_target(*state.live,why,state.app_actions.administrator):std::optional<AppTarget>{};
        ImGui::BeginDisabled(!restart||bool(state.select_slot)||actions.recovery_preparing);if(ImGui::MenuItem(tr("Restart selected GPU (PnP)")))actions.restart_device=restart;ImGui::EndDisabled();
        ImGui::EndMenu();
    }
    if(!(state.live&&state.live->data.radeon)&&ImGui::BeginMenu(tr("Clocks"))) {
        if(classic)classic_clocks_body(state);
        const auto* live = state.live.get();
        if (live && live->verifying_clock_offsets) {
            if (ImGui::MenuItem(tr("Stop after current clock offset"))) state.clock_checks_cancel_requested = true;
        } else {
            const bool ready = live && !state.preview && state.controls_unlocked && live->data.connected &&
                !live->busy && !live->opening && !live->paused && !state.select_slot;
            const bool available = ready && std::any_of(live->data.advanced_controls.begin(),
                live->data.advanced_controls.end(), [](const AdvancedControl& row) {
                    return row.clock_check == ClockCheck::candidate && row.can_verify;
                });
            if (ImGui::MenuItem(tr("Verify all clock offsets at P0"), nullptr, false, available)) {
                Command command; command.operation = Command::Operation::verify_all_clock_offsets;
                state.commands.push_back(std::move(command));
            }
            if (live && live->paused) classic_menu_hint(tr("Turn Monitoring on first."));
            const bool has_known = live && std::any_of(live->data.advanced_controls.begin(),
                live->data.advanced_controls.end(), [](const AdvancedControl& row) {
                    return row.clock_check == ClockCheck::known_pattern;
                });
            if (has_known && ImGui::BeginMenu(tr("Recheck a known offset at P0"), ready)) {
                for (const auto& row : live->data.advanced_controls) {
                    if (row.clock_check != ClockCheck::known_pattern) continue;
                    const auto label = row.label + " [" + std::to_string(row.id.domain) + "]"; // two controls can share a name
                    if (ImGui::MenuItem(label.c_str(), nullptr, false, row.can_verify && !row.binding.empty())) {
                        Command command; command.operation = Command::Operation::verify_clock_offset;
                        command.advanced = row.id;
                        command.expected_binding = row.binding;
                        state.commands.push_back(std::move(command));
                    }
                }
                ImGui::EndMenu();
            }
        }
        ImGui::BeginDisabled(state.preview || !state.live);
        if(ImGui::MenuItem(tr("Frequency locks / legacy P0...")))state.frequency_view.open=true;
        if(ImGui::MenuItem(tr("Voltage admission / V/F policies..."))){state.page=Page::advanced;state.open_voltage_policy_requested=true;if(state.classic_floating[1])state.classic_float_focus[1]=true;}
        if(ImGui::MenuItem(tr("Power feedback ratios..."))){state.page=Page::advanced;state.open_power_integral_requested=true;if(state.classic_floating[1])state.classic_float_focus[1]=true;}
        if(ImGui::MenuItem(tr("Power saving..."))){state.page=Page::advanced;state.open_power_saving_requested=true;if(state.classic_floating[1])state.classic_float_focus[1]=true;}
        if(ImGui::MenuItem(tr("Clock gating / PCIe..."))){state.page=Page::advanced;state.open_clock_gating_requested=true;if(state.classic_floating[1])state.classic_float_focus[1]=true;}
        ImGui::EndDisabled();
        ImGui::EndMenu();
    }
    if(ImGui::BeginMenu(tr("Help"))) {
        // 1.9.1 lists Keyboard shortcuts only where a V/F curve applies; Classic
        // uses the same curve test as its Clocks menu.
        const bool shortcuts=!classic||(!state.preview&&state.live&&!state.live->data.curve.empty());
        if(shortcuts&&ImGui::MenuItem(tr("Keyboard shortcuts")))actions.shortcuts_open=true;
        if(ImGui::MenuItem(classic?tr("Licences"):tr("Licences / bundled sources")))actions.licences_open=true;
        if(ImGui::MenuItem(classic?tr("About"):tr("About Druta")))actions.about_open=true;
        ImGui::EndMenu();
    }
    draw_appearance(state);
    ImGui::EndMenuBar();
    if(classic){
        // Dear PyGui's viewport menu bar is its own bordered window: a 1 px
        // border-colour line closes the bar's last row.
        auto* window=ImGui::GetCurrentWindow();const ImRect bar=window->MenuBarRect();
        window->DrawList->PushClipRect(window->Rect().Min,window->Rect().Max);
        window->DrawList->AddRectFilled({bar.Min.x,bar.Max.y-1},bar.Max,ImGui::GetColorU32(ImGuiCol_Border));
        window->DrawList->PopClipRect();
    }
}
static void draw_bios_clock_prompt(ViewState& state) {
    auto& prompt = state.bios_clock_prompt;
    if (!prompt || prompt->choice != ViewState::BiosClockPrompt::Choice::none) return;
    const auto live = state.live;
    if (!live || live->generation != prompt->generation) { prompt.reset(); return; }
    // The question about raised limits comes first: two modals here would close each other every frame.
    if (!state.preview && live->data.tuning.marker.state == HeadroomMarkerStatus::State::raised) return;
    using Choice = ViewState::BiosClockPrompt::Choice;
    const char* title = tr_label("BIOS clocks in this profile###druta_bios_clocks");
    if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
    const float width = std::min(40 * ImGui::GetFontSize(), ImGui::GetMainViewport()->WorkSize.x);
    ImGui::SetNextWindowSize({width, 0});
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize)) return;
    if (!prompt->problem.empty()) {
        ImGui::TextWrapped("%s", tr("This profile holds values for the BIOS that cannot be set now:"));
        ImGui::TextWrapped("%s", prompt->problem.c_str());
        ImGui::Spacing();
    } else {
        ImGui::TextWrapped("%s", prompt->restore ? tr("This profile was saved with the card's original BIOS values. Going back to them needs a restart of the graphics driver:")
                                                : tr("This profile changes values in the BIOS. That needs a restart of the graphics driver:"));
        ImGui::Spacing();
        ImGui::BeginChild("##changes", {0, std::min(14.0f, prompt->edits.size() * 1.0f + 1) * ImGui::GetTextLineHeightWithSpacing()});
        draw_pascal_clock_changes(prompt->table, prompt->edits);
        ImGui::EndChild();
        ImGui::Spacing();
        ImGui::TextWrapped("%s", tr("Druta closes, the screen goes black for a few seconds, and Druta opens again and loads the rest of the profile. "
                                    "An unstable clock can leave the display black."));
        ImGui::TextWrapped("%s", tr("If Windows cannot start normally, open an administrator command prompt in Safe Mode "
                                    "and run druta-ui.exe --recover-clock-overrides from the Druta folder."));
        std::string why;
        const bool can_restart = restart_device_target(*live, why, state.app_actions.administrator).has_value() && state.controls_unlocked;
        if (!can_restart) ImGui::TextWrapped("%s", state.controls_unlocked ? why.c_str() : tr("Unlock controls to apply this profile"));
        ImGui::Spacing();
        ImGui::BeginDisabled(!can_restart || live->busy || live->opening);
        if (ImGui::Button(tr("Restart driver and apply"))) prompt->choice = Choice::restart;
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    if (ImGui::Button(tr("Load without these"))) prompt->choice = Choice::leave;
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel"))) prompt->choice = Choice::cancel;
    if (prompt->choice != Choice::none) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
// No close button: an unanswered raise also withholds new raises and a sign-in profile. It goes
// away by itself when the values are no longer on the card.
static void draw_raised_limits_dialog(ViewState& state) {
    const auto live = state.live;
    if (state.preview || !live || live->data.tuning.marker.state != HeadroomMarkerStatus::State::raised) return;
    auto& a = state.app_actions;
    const auto& raise = live->data.tuning.marker.raise;
    const char* title = tr_label("Voltage limits still raised###druta_limits_raised");
    if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
    const float width = std::min(40 * ImGui::GetFontSize(), ImGui::GetMainViewport()->WorkSize.x);
    ImGui::SetNextWindowSize({width, 0});
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize)) return;
    const auto count = [&] { a.other_windows = a.count_other_windows(); a.other_windows_counted = ImGui::GetTime(); };
    if (a.other_windows_counted < 0 || ImGui::GetTime() - a.other_windows_counted >= 1) count();
    const auto fields = raise.fields();
    if (raise.hold_mv) ImGui::TextWrapped(tr("The last Druta session ended without restoring the voltage limits it raised while holding %.2f mV (%s). They are still raised on this card."), *raise.hold_mv, fields.c_str());
    else ImGui::TextWrapped(tr("The last Druta session ended without restoring the voltage limits it raised (%s). They are still raised on this card."), fields.c_str());
    ImGui::Spacing();
    ImGui::TextWrapped("%s", tr("Because this session started with them raised, 'Reset controls' would treat the raised values as this card's starting values."));
    ImGui::Spacing();
    ImGui::TextWrapped("%s", tr("A GPU device restart (PnP) has returned the voltage limits to the card's own values on the card it was tested on; it is not proven on every GPU. After the restart Druta opens again and checks this card again. Druta will close and the screen may go black for a few seconds."));
    if (!a.waiting_startup_profile.empty()) {
        ImGui::Spacing();
        ImGui::TextWrapped(tr("The startup profile '%s' is waiting for this answer. After a restart it does not run again this boot; load it by hand."), a.waiting_startup_profile.c_str());
    }
    if (a.other_windows != 0u) {
        ImGui::Spacing();
        if (a.other_windows) ImGui::TextWrapped(tr("%u other Druta window(s) are open (on this or another card). Close them before restarting the GPU, so the device is not pulled from under them."), *a.other_windows);
        else ImGui::TextWrapped("%s", tr("Close any other Druta window before restarting."));
    }
    ImGui::Spacing();
    std::string why;
    const auto target = restart_device_target(*live, why, a.administrator);
    ImGui::BeginDisabled(!target || bool(state.select_slot) || a.recovery_preparing);
    if (ImGui::Button(tr("Restart GPU device (PnP)"))) {
        count();
        // An unknown count is only a warning: the card must not stay without this way out.
        if (!a.other_windows.value_or(0)) a.restart_device = target;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(live->busy || live->opening || a.recovery_preparing);
    if (ImGui::Button(tr("Keep them for now"))) {
        Command keep;
        keep.operation = Command::Operation::keep_raised_limits;
        state.commands.push_back(std::move(keep));
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("%s", tr("needs Druta running as administrator"));
    // The result window is behind this one.
    if (!a.status.empty()) ImGui::TextWrapped("%s", a.status.c_str());
    ImGui::EndPopup();
}
void draw_app_actions_windows(ViewState& state) {
    auto& a=state.app_actions;
    draw_raised_limits_dialog(state);
    draw_bios_clock_prompt(state);
    if(a.report_open) {
        first_window_size(780,560);
        if(ImGui::Begin(tr_label("Selected-device report###druta_device_report"),&a.report_open,ImGuiWindowFlags_NoSavedSettings)) {
            if(!a.report)capture_report(state);
            if(a.report) {
                if(state.live && !app_target_matches(a.report->target,*state.live))
                    ImGui::TextWrapped(tr("The selected adapter or session changed. This report remains the explicitly captured earlier snapshot; capture again to save the current adapter."));
                ImGui::BeginDisabled(!state.live || bool(state.select_slot));
                if(ImGui::Button(tr("Capture selected snapshot")))capture_report(state);
                ImGui::EndDisabled();ImGui::SameLine();
                if(ImGui::Button(tr("Copy report"))){ImGui::SetClipboardText(a.report->text.c_str());a.status=tr("Captured report copied.");}
                ImGui::SameLine();
                ImGui::BeginDisabled(!state.live || bool(state.select_slot) || !app_target_matches(a.report->target,*state.live));
                if(ImGui::Button(tr("Save report...")))a.save_report_requested=true;
                ImGui::EndDisabled();
                ImGui::TextWrapped("%s",a.status.c_str());
                push_classic_mono();readonly_text_box("##device-report",a.report->text,{-1,-1});ImGui::PopFont();
            } else ImGui::TextDisabled(tr("No selected session snapshot is available."));
        }ImGui::End();
    }
    if(a.shortcuts_open) {
        first_window_size(700,400);
        if(ImGui::Begin(tr_label("Keyboard shortcuts###druta_shortcuts"),&a.shortcuts_open,ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::TextWrapped(tr("Classic edits the retained curve selection across this window, including other pages and a collapsed editor. Focused edits only inside its focused curve editor. Text entry and active widgets retain their own keys."));
            const double bin=state.live?state.live->data.curve_step_khz/1000.0:0;
            if(bin>0)ImGui::Text(tr("W / S: +/- %.9g MHz; Shift: +/- %.9g MHz"),bin,3*bin);
            else ImGui::TextDisabled(tr("W / S: one card-reported bin (unavailable until a curve is read)"));
            ImGui::TextUnformatted(tr("A / D: previous / next actual point; Shift: three points"));
            ImGui::TextWrapped(tr("Ctrl+Z: undo staged edit; Ctrl+Y or Ctrl+Shift+Z: redo staged edit. These never write to the GPU. Undo hardware write is a separate explicit action."));
            ImGui::TextWrapped(tr("Ctrl+H: hold selected configured point or release this session's owned hold. Eligibility, unlock, ownership and readback checks still apply."));
            ImGui::TextWrapped(tr("Drag a large dot vertically to edit; drag empty plot space to pan; wheel to zoom; Fit view restores bounds. Classic tabs drag off the selector to float; Dock back or closing returns the page."));
            if(state.hotkey_available)ImGui::TextUnformatted(tr("Ctrl+Shift+F11: restore the minimized window"));
            else ImGui::TextDisabled(tr("Restore shortcut unavailable; use the taskbar."));
        }ImGui::End();
    }
    if(a.licences_open) {
        first_window_size(850,610);
        if(ImGui::Begin(tr_label("Licences and bundled sources###druta_licences"),&a.licences_open,ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::TextWrapped(tr("These texts are read from the files bundled beside this executable. Missing sources are reported explicitly."));
            if(ImGui::BeginTabBar("bundled-notices")) {
                for(auto& notice:a.notices)if(ImGui::BeginTabItem(notice.title.c_str())) {
                    ImGui::Text(tr("Source: %s%s"),notice.source.c_str(),notice.available?"":tr(" (unavailable)"));
                    if(ImGui::Button(tr("Copy source text")))ImGui::SetClipboardText(notice.text.c_str());
                    readonly_text_box("##notice",notice.text,{-1,-1});ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            if(a.notices.empty())ImGui::TextDisabled(tr("Bundled files have not been loaded by this host."));
        }ImGui::End();
    }
    if(a.about_open) {
        first_window_size(650,360);
        if(ImGui::Begin(tr_label("About Druta###druta_about"),&a.about_open,ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::Text(DRUTA_APP_NAME " " DRUTA_APP_VERSION "%s", tr(" — native frontend"));
            ImGui::TextUnformatted("Copyright (C) 2026 Thermetery Technology Co Limited");
            ImGui::TextWrapped(tr("GNU General Public License, version 3 or later. See Licences for the complete bundled COPYING text and third-party notices."));
            ImGui::Text("Dear ImGui %s / ImPlot %s / nlohmann JSON",IMGUI_VERSION,IMPLOT_VERSION);
            ImGui::TextWrapped(tr("Reported capability and telemetry availability belong to the current adapter; incomplete evidence is shown explicitly."));
            ImGui::TextWrapped(tr("The Classic profile bar can apply a selected profile at Windows sign-in. "
                "A second window opens one explicit PCI slot with that card's expected GPU UUID and receives no startup tuning settings."));
            ImGui::TextWrapped(tr("Selecting a different GPU during an owned V/F hold opens that GPU in a second window."));
            if(ImGui::Button(tr("View licences / bundled sources")))a.licences_open=true;
        }ImGui::End();
    }
    if(!a.status.empty() && !a.report_open) {
        bool open=true;first_window_size(620,140);
        if(ImGui::Begin(tr_label("Druta action result###druta_app_action_result"),&open,ImGuiWindowFlags_NoSavedSettings))
            ImGui::TextWrapped("%s",a.status.c_str());
        ImGui::End();if(!open)a.status.clear();
    }
}
}
