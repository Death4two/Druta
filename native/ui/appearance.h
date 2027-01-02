// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "custom_skin.h"
#include "translations.h"
#include <map>
#include <optional>
#include <string>

namespace druta::ui {
struct ViewState;
struct Appearance {
    Language language = Language::english;
    bool chinese_font = true;
    CustomSkin skin;
    std::filesystem::path skin_path; // empty for the layout's colours and for a built-in theme
    bool neon = false;
    bool choose_skin = false;
    enum class Guide { none, themes, translations } guide = Guide::none;
    bool changed = false;
    // As restored; the view owns the layout in use.
    std::optional<bool> focused;
    bool i2c_auto_connect = false;
    // The XOC + Rail + I2C switch. Unasked until the user agrees to it once.
    enum class Limits { unasked, off, on } limits = Limits::unasked;
    // The Direct access switch of Radeon cards.
    bool radeon_direct_access = false;
    // The sign-in profile is the slot that was loaded or saved last.
    bool startup_follow_last = false;
    std::string error;
    bool load(const std::filesystem::path& path);
    void use_default();
    void use_neon();
    void restore(const std::filesystem::path& preferences);
    // Writes what changed here since the last restore or save; another window may have changed the rest.
    void save(const std::filesystem::path& preferences);
    std::map<std::string, std::string> stored;
};
void draw_appearance(ViewState& state);
}
