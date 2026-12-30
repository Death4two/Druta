// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "imgui_internal.h"

namespace druta::ui::test {
// Limits and the V/F curve editor start closed on Classic's Control page. A test of their contents opens them, once
// per window, as a user would.
inline bool open_control_sections = true;
inline void open_control_sections_from_now_on() {
    ImGuiContextHook hook; hook.Type = ImGuiContextHookType_NewFramePost;
    hook.Callback = [](ImGuiContext* context, ImGuiContextHook*) {
        if (!open_control_sections) return;
        const auto open = [](ImGuiWindow* window, ImGuiID id) { if (window->StateStorage.GetInt(id, -1) == -1) window->StateStorage.SetInt(id, 1); };
        for (auto* window : context->Windows) {
            if (window->IDStack.empty()) continue;  // ImGui freed it: not drawn for a minute
            open(window, window->GetID("V/F curve editor"));
            open(window, ImHashStr("Limits", 0, window->GetID("classic-control-columns")));
        }
    };
    ImGui::AddContextHook(ImGui::GetCurrentContext(), &hook);
}
}
