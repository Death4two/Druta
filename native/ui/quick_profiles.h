// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "profile_library.h"
#include <array>

namespace druta::ui {
// The slots of one card, like each card's own five in other tools.
struct QuickProfileCard {
    std::string uuid, pci_slot;
    bool operator==(const QuickProfileCard& o) const { return uuid == o.uuid && pci_slot == o.pci_slot; }
};
struct QuickProfileSlots {
    std::array<std::string, 5> ids{};
};

struct ToolbarProfileSaveRequest {
    uint64_t generation = 0;
    std::string name;
    std::size_t slot = 0;
    std::string expected_slot_id; // what the slot held when it was chosen
    std::string replace_id;
    std::optional<ProfileJson> replace_document;
    ProfileScope scope = ProfileScope::full_tune;
};
struct ToolbarProfileSaveResult {
    ProfileLibraryEntry entry;
    std::optional<QuickProfileSlots> slots;
    std::string settings_error;
    std::string notice; // What the capture left out, when anything.
};
// omitted_derived: named currents the capture left out because the driver derived them from
// the board request. An update may drop those current_limits_ma keys also when another read failed.
ToolbarProfileSaveResult save_toolbar_profile(const ProfileLibraryDirectory& native, const std::wstring& settings,
    const ToolbarProfileSaveRequest&, const ProfileJson& captured, const QuickProfileCard& card,
    const std::vector<std::pair<uint32_t, std::string>>& omitted_derived = {});
std::wstring quick_profile_settings_path();
// A card without slots of its own takes over its profiles from the five that all cards shared before.
QuickProfileSlots load_quick_profiles(const std::wstring& path, const std::vector<ProfileLibraryEntry>& library,
                                      const QuickProfileCard& card);
QuickProfileSlots assign_quick_profile(const std::wstring& path, const std::vector<ProfileLibraryEntry>& library,
                                      const QuickProfileCard& card, std::size_t slot, const std::string& profile_id);
}
