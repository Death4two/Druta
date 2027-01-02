// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "quick_profiles.h"
#include "file_update_lock.h"
#include "python_full_profile.h"
#include "radeon_profile.h"
#include <set>
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <stdexcept>

namespace druta::ui {
namespace {
bool available(const ProfileLibraryEntry& entry, const QuickProfileCard& card) {
    return !entry.autosave && !entry.id.empty() && entry.error.empty() && entry.document && entry.description.valid &&
        !card.uuid.empty() && same_card(entry.description, card.uuid, card.pci_slot);
}

struct QuickSettings {
    QuickProfileSlots shared;         // the five slots of all cards, from before each card had its own
    std::optional<QuickProfileSlots> own;
    ProfileJson document = {{"version", 1}};
};

QuickProfileSlots read_slots(const ProfileJson& list) {
    QuickProfileSlots slots;
    if (!list.is_array() || list.size() != slots.ids.size()) throw std::runtime_error("Unrecognized quick profile settings");
    for (std::size_t i = 0; i < slots.ids.size(); ++i) {
        const auto& id = list[i].get_ref<const std::string&>();
        const auto current = slots.ids.begin() + i;
        if (!id.empty() && std::find(slots.ids.begin(), current, id) != current)
            throw std::runtime_error("Duplicate quick profile assignment");
        *current = id;
    }
    return slots;
}

QuickSettings read_settings(const std::wstring& path, const QuickProfileCard& card) {
    QuickSettings settings;
    if (!std::filesystem::exists(path)) return settings;
    settings.document = read_profile(path);
    const auto& doc = settings.document;
    if (doc.value("version", 0) != 1 || !doc.contains("slots")) throw std::runtime_error("Unrecognized quick profile settings");
    settings.shared = read_slots(doc["slots"]);
    const auto cards = doc.find("cards");
    if (cards == doc.end()) return settings;
    if (!cards->is_object()) throw std::runtime_error("Unrecognized quick profile settings");
    const auto own = cards->find(card.uuid);
    if (own != cards->end()) settings.own = read_slots(*own);
    return settings;
}

void write_settings(const std::wstring& path, QuickSettings& settings, const QuickProfileCard& card) {
    settings.document["slots"] = settings.shared.ids; // an older Druta still reads these
    settings.document["cards"][card.uuid] = settings.own->ids;
    write_profile(path, settings.document);
}

// The catalog intentionally groups jointly applied fields (power, fan, V/F) under
// one target. An update must also retain the individually captured rows in those groups.
std::set<std::string> saved_controls(const ProfileJson& document, const ProfileDescription& description) {
    std::set<std::string> controls(description.targets.begin(), description.targets.end());
    if (description.scope == ProfileScope::curve) {
        for (const auto& point : document.at("points"))
            controls.insert("V/F point " + point.at("idx").dump() + " at " + ProfileJson(point.at("volt_mv").get<double>()).dump());
    }
    if (description.scope != ProfileScope::python_full_tune) return controls;

    const auto& source = python_full_source(document);
    const auto add_rows = [&](const char* group, const char* field) {
        if (!controls.count(group) || !source.contains(field) || source[field].is_null()) return;
        for (auto row = source[field].begin(); row != source[field].end(); ++row) {
            std::string key = std::string(field) + "[" + row.key() + "]";
            controls.insert(key);
            if (row->is_object() && row->contains("channel") && row->contains("type"))
                controls.insert(key + "/" + row->at("channel").dump() + "/" + row->at("type").dump());
        }
    };
    add_rows("clock:core", "vf_deltas");
    for (const auto field : {"current_limits_ma", "power_policies", "power_policy_pins"})
        add_rows("power:*", field);
    add_rows("annotation:power", "power_policy_names");
    if (controls.count("power:*") && source.contains("power_limit_mw") && !source["power_limit_mw"].is_null())
        controls.insert("power_limit_mw");
    if (controls.count("fan:policy") && source.contains("fan_control_state") && source["fan_control_state"].is_object()) {
        const auto& state = source["fan_control_state"];
        for (const auto& fan : state.at("fans"))
            controls.insert("fan " + state.at("source").dump() + "/" + fan.at("id").dump());
    }
    if (controls.count("i2c:controller")) {
        const auto& controller = source.at("i2c");
        for (const auto field : {"sha256", "port", "addr7", "rail", "format"})
            if (controller.contains(field) && !controller[field].is_null())
                controls.insert(std::string("i2c ") + field + "/" + controller[field].dump());
    }
    return controls;
}

void set_slot(QuickProfileSlots& slots, std::size_t slot, const std::string& id) {
    const auto existing = std::find(slots.ids.begin(), slots.ids.end(), id);
    if (existing == slots.ids.end()) slots.ids[slot] = id;
    else std::swap(slots.ids[slot], *existing);
}

// The shared slots that hold a profile of this card, at the same numbers.
QuickProfileSlots own_part(const QuickProfileSlots& shared, const std::vector<ProfileLibraryEntry>& library,
                           const QuickProfileCard& card) {
    QuickProfileSlots own;
    for (std::size_t i = 0; i < own.ids.size(); ++i)
        if (std::any_of(library.begin(), library.end(), [&](const auto& entry) {
                return entry.id == shared.ids[i] && available(entry, card);
            })) own.ids[i] = shared.ids[i];
    return own;
}
}

ToolbarProfileSaveResult save_toolbar_profile(const ProfileLibraryDirectory& native, const std::wstring& settings,
    const ToolbarProfileSaveRequest& request, const ProfileJson& captured, const QuickProfileCard& card,
    const std::vector<std::pair<uint32_t, std::string>>& omitted_derived) {
    if (request.scope != ProfileScope::daily && request.scope != ProfileScope::curve && request.scope != ProfileScope::full_tune)
        throw std::runtime_error("Choose Daily / Advanced, V/F curve, or Full tune");
    if (request.slot >= QuickProfileSlots{}.ids.size()) throw std::runtime_error("Choose the quick profile slot again");
    const bool update = !request.replace_id.empty();
    if (update != request.replace_document.has_value())
        throw std::runtime_error("Review the existing named profile before updating it");

    const auto inspect = [&](const ProfileJson& document) {
        auto description = inspect_profile(document);
        const auto scope = capture_scope(description.scope);
        if (!description.valid) throw std::runtime_error("Invalid captured profile: " + description.error);
        if (scope != request.scope || card.uuid.empty() || card.pci_slot.empty() ||
            !same_card(description, card.uuid, card.pci_slot))
            throw std::runtime_error("Profile capture scope or target GPU differs from the requested profile");
        return description;
    };
    ToolbarProfileSaveResult result;
    auto& entry = result.entry;
    entry.description = inspect(captured);
    result.notice = derived_current_note(omitted_derived);
    const auto note = [&](const std::string& text) { result.notice += (result.notice.empty() ? "" : "; ") + text; };
    if (is_radeon_profile(captured)) if (const auto missing = radeon_profile_note(parse_radeon_profile(captured)); !missing.empty()) note(missing);
    if (!entry.description.incomplete.empty()) note(missing_settings_note(entry.description.incomplete));
    if (request.replace_document) {
        const auto old = saved_controls(*request.replace_document, inspect(*request.replace_document));
        const auto current = saved_controls(captured, entry.description);
        std::set<std::string> derived;
        for (const auto& omitted : omitted_derived) derived.insert("current_limits_ma[" + std::to_string(omitted.first) + "]");
        std::string dropped;
        for (const auto& control : old) {
            if (current.count(control) || derived.count(control)) continue;
            // Its details say nothing more once the controller itself is gone.
            if (control.compare(0, 4, "i2c ") == 0 && !current.count("i2c:controller")) continue;
            // After a failed read the old profile may hold the only copy. A control that is just no longer in use may go.
            if (!entry.description.incomplete.empty())
                throw std::runtime_error("The new capture omitted " + control + ". Retry or save it under a new name.");
            dropped += (dropped.empty() ? "" : ", ") + control;
        }
        if (!dropped.empty()) note("No longer in this profile: " + dropped);
    }
    entry.name = profile_library_named_stem(request.name);
    entry.path = profile_library_named_path(native, request.name);
    entry.id = profile_library_id(entry.path);
    entry.source = native.source;
    entry.document = captured;
    if (request.replace_document && request.replace_id != entry.id)
        throw std::runtime_error("The update must use the reviewed file in the native named library");

    // Use the same lock as quick-slot assignment, from the last slot check through
    // the file commit and pin. A failed capture or stale request cannot move a slot.
    FileUpdateLock slot_lock(settings);
    auto quick = read_settings(settings, card);
    if (!quick.own) quick.own.emplace();
    if (quick.own->ids[request.slot] != request.expected_slot_id)
        throw std::runtime_error("The quick profile slot changed. Choose the destination again.");
    if (request.replace_document)
        write_profile(entry.path, captured, ProfileWriteMode::update_only, &*request.replace_document);
    else
        write_profile(entry.path, captured, ProfileWriteMode::create_only);
    try {
        set_slot(*quick.own, request.slot, entry.id);
        write_settings(settings, quick, card);
        result.slots = std::move(quick.own);
    } catch (const std::exception& error) {
        result.settings_error = error.what();  // The named profile is already durable and remains selectable.
    }
    return result;
}

std::wstring quick_profile_settings_path() {
    const auto native = discover_profile_directories().front();
    return (std::filesystem::path(native.path).parent_path() / L"quick-profiles.json").wstring();
}

QuickProfileSlots load_quick_profiles(const std::wstring& path, const std::vector<ProfileLibraryEntry>& library,
                                      const QuickProfileCard& card) {
    if (card.uuid.empty()) return {};
    auto settings = read_settings(path, card);
    if (settings.own) return *settings.own;
    if (own_part(settings.shared, library, card).ids == QuickProfileSlots{}.ids) return {};
    FileUpdateLock lock(path);
    settings = read_settings(path, card);
    if (!settings.own) {
        settings.own = own_part(settings.shared, library, card);
        write_settings(path, settings, card);
    }
    return *settings.own;
}

QuickProfileSlots assign_quick_profile(const std::wstring& path, const std::vector<ProfileLibraryEntry>& library,
                                      const QuickProfileCard& card, std::size_t slot, const std::string& profile_id) {
    if (slot >= QuickProfileSlots{}.ids.size()) throw std::out_of_range("Invalid quick profile slot");
    if (std::none_of(library.begin(), library.end(), [&](const auto& entry) {
            return entry.id == profile_id && available(entry, card);
        }))
        throw std::runtime_error("Choose an available named profile");

    FileUpdateLock lock(path);
    auto settings = read_settings(path, card);
    if (!settings.own) settings.own = own_part(settings.shared, library, card);
    set_slot(*settings.own, slot, profile_id);
    write_settings(path, settings, card);
    return *settings.own;
}
}
