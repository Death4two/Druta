// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "limits_switch.h"
#include "appearance.h"
#include "theme.h"
#include "translations.h"
#include "imgui.h"
#include <algorithm>

namespace druta::ui {
namespace {
constexpr char question_title[] = "XOC, rail limits and I2C";

bool agreed() {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 maximum(viewport->WorkSize.x * .94f, viewport->WorkSize.y * .92f);
    ImGui::SetNextWindowSizeConstraints({std::min(520 * scale, maximum.x), 0}, maximum);
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Appearing, {.5f, .5f});
    if (!ImGui::BeginPopupModal(tr_label(question_title), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return false;
    ImGui::TextWrapped("%s", tr("This turns on three things, for this card and every other one:"));
    ImGui::Spacing();
    ImGui::Bullet(); ImGui::TextWrapped("%s", tr("XOC: wider power, voltage and clock ranges."));
    ImGui::Bullet(); ImGui::TextWrapped("%s", tr("Rail limits: the driver's voltage limits of each rail can be changed."));
    ImGui::Bullet(); ImGui::TextWrapped("%s", tr("I2C: the voltage controller on the board can be set directly, past the limits of the GPU."));
    ImGui::Spacing();
    ImGui::TextWrapped("%s", tr("Values that are too high can permanently damage the card. Turning this on changes no value by itself."));
    ImGui::Spacing();
    ImGui::TextWrapped("%s", tr("Druta saves your answer and does not ask again, also after an update or with another card. "
        "You can turn the switch off at any time."));
    ImGui::Separator();
    if (ImGui::Button(tr("Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    const bool yes = ImGui::Button(tr("I agree, turn on"));
    if (yes) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return yes;
}
}
void draw_direct_access_switch(const SessionSnapshot& s, bool unlocked, Appearance& prefs, DirectAccessFollow& follow) {
    if (!DirectAccessFollow::offered(s.data)) return;
    bool on = follow.wanted() || s.data.radeon->clocks_ready;
    const bool ready = s.data.connected && !s.opening && !s.busy;
    ImGui::BeginDisabled(!ready || (!on && (!unlocked || !s.data.identity.admin)));
    if (gate_switch(tr_label("Direct access"), &on)) {
        prefs.radeon_direct_access = on;
        prefs.changed = true;
        follow.set(on, true);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
        ImGui::TextUnformatted(tr("Opens the voltage regulators, SOCCLK and FCLK. For this Druta loads a small register driver (InpOut) while this is on. "
            "Druta keeps the setting and turns it on again at the next start.\nTurning it off unloads the driver. What is set on the card stays."));
        ImGui::TextUnformatted(tr("While it is loaded, every program on this PC can reach physical memory through it. Windows refuses it while Memory integrity is on."));
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    ImGui::SameLine();
}
void draw_limits_switch(const SessionSnapshot& s, bool unlocked, Appearance& prefs, LimitsFollow& follow,
    double flash_until, bool incomplete) {
    const auto choose = [&](bool on) {
        prefs.limits = on ? Appearance::Limits::on : Appearance::Limits::off;
        prefs.changed = true;
        follow.set(on, true);
    };
    bool on = !incomplete && (follow.wanted() || LimitsFollow::any_on(s.data));
    const bool flashing = flash_until > ImGui::GetTime();
    if (flashing) {
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.95f, 0.55f, 0.08f, 1));
        ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(1, 1, 1, 1));
    }
    const bool ready = s.data.connected && !s.opening && !s.busy;
    ImGui::BeginDisabled(!ready || (!unlocked && !on));
    if (gate_switch(limits_switch_label, &on)) {
        if (on && prefs.limits == Appearance::Limits::unasked) ImGui::OpenPopup(tr_label(question_title));
        else choose(on);
    }
    ImGui::EndDisabled();
    if (flashing) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        std::string text = tr("Wider power, voltage and clock ranges (XOC), the voltage limits of each rail, and the voltage controller on the "
            "board over I2C. Druta keeps the setting for every card.\nTurning it off also takes back the voltages Druta set over I2C.");
        if (const auto missing = follow.missing(s); !missing.empty()) text += std::string("\n") + tr("Not available on this card: ") + missing;
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    if (agreed()) choose(true);
}
}
