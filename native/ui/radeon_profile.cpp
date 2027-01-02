/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "radeon_profile.h"
#include <stdexcept>

namespace druta::ui {
namespace {
constexpr char format_name[] = "druta-radeon-tune";
constexpr std::pair<int, const char*> field_keys[]{{od8::core_max, "core_max_mhz"}, {od8::core_min, "core_min_mhz"}, {od8::memory_max, "memory_max_mhz"},
    {od8::power_percent, "power_limit_percent"}, {od8::tdc_percent, "current_limit_percent"}, {od8::core_voltage, "core_voltage_mv"},
    {od8::memory_timing, "memory_timing"}, {od8::zero_rpm, "zero_rpm"}, {od8::zero_rpm_stop, "zero_rpm_stop_c"}};
constexpr const char* clock_keys[]{"socclk", "fclk"};
constexpr std::pair<Rail, const char*> rail_keys[]{{Rail::core, "vddgfx"}, {Rail::soc, "vddsoc"}, {Rail::usr, "vddusr"}, {Rail::memory, "vmem"}, {Rail::vddci, "vddci"}};

std::string field_key(int field) {
    for (const auto& [number, key] : field_keys) if (number == field) return key;
    const int at = field - od8::fan_curve;
    return od8::is_fan_curve(field) ? std::string(at % 2 ? "fan_speed_" : "fan_temperature_") + std::to_string(at / 2 + 1) : std::string{};
}
int field_of(const std::string& key) {
    for (const auto& [number, name] : field_keys) if (key == name) return number;
    for (int field = od8::fan_curve; od8::is_fan_curve(field); ++field) if (key == field_key(field)) return field;
    throw std::runtime_error("This Radeon profile has an unknown setting: " + key);
}
int number(const ProfileJson& value, const std::string& name) {
    if (!value.is_number_integer() || value.get<double>() < -1e6 || value.get<double>() > 1e6) throw std::runtime_error("This Radeon profile has no usable number for " + name);
    return value.get<int>();
}
std::string text(const ProfileJson& value) {
    if (!value.is_string() || value.get_ref<const std::string&>().empty() || value.get_ref<const std::string&>().size() > 4096) throw std::runtime_error("This Radeon profile names no card");
    return value.get<std::string>();
}
// Nothing in the file may be passed over: it would be a setting that the user expects and does not get.
void only(const ProfileJson& object, std::initializer_list<const char*> names) {
    if (!object.is_object()) throw std::runtime_error("This Radeon profile is damaged");
    for (const auto& item : object.items()) {
        bool known = false;
        for (const char* name : names) known = known || item.key() == name;
        if (!known) throw std::runtime_error("This Radeon profile has an unknown part: " + item.key());
    }
}
}
bool is_radeon_profile(const ProfileJson& document) { return document.is_object() && document.value("format", ProfileJson()) == format_name; }

ProfileJson radeon_profile_document(const RadeonProfile& profile) {
    ProfileJson out{{"format", format_name}, {"version", 1}, {"target", {{"uuid", profile.uuid}, {"slot", profile.slot}}}};
    const auto value = [](const auto& v) { return v ? ProfileJson(*v) : ProfileJson(nullptr); };
    for (const auto& [field, wanted] : profile.settings) out["settings"][field_key(field)] = value(wanted);
    for (size_t i = 0; i < profile.clocks.size(); ++i) if (const auto& clock = profile.clocks[i])
        out["clocks"][clock_keys[i]] = {{"minimum_mhz", value(clock->low)}, {"maximum_mhz", value(clock->high)}};
    for (const auto& [rail, key] : rail_keys) if (const auto found = profile.offsets.find(rail); found != profile.offsets.end()) out["regulators"]["offsets_mv"][key] = found->second;
    if (profile.current_scale) out["regulators"]["current_scale_percent"] = *profile.current_scale;
    if (!profile.incomplete.empty()) out["incomplete"] = profile.incomplete;
    return out;
}
RadeonProfile parse_radeon_profile(const ProfileJson& document) {
    if (!is_radeon_profile(document)) throw std::runtime_error("This is not a profile of a Radeon card");
    only(document, {"format", "version", "target", "settings", "clocks", "regulators", "incomplete"});
    if (document.value("version", ProfileJson()) != 1) throw std::runtime_error("This Radeon profile is from a newer Druta");
    if (!document.contains("target")) throw std::runtime_error("This Radeon profile names no card");
    RadeonProfile out;
    only(document["target"], {"uuid", "slot"});
    out.uuid = text(document["target"].value("uuid", ProfileJson()));
    out.slot = text(document["target"].value("slot", ProfileJson()));
    if (document.contains("settings")) {
        if (!document["settings"].is_object()) throw std::runtime_error("This Radeon profile is damaged");
        for (const auto& item : document["settings"].items())
            out.settings[field_of(item.key())] = item.value().is_null() ? std::nullopt : std::optional<int>(number(item.value(), item.key()));
    }
    if (document.contains("clocks")) {
        only(document["clocks"], {clock_keys[0], clock_keys[1]});
        for (size_t i = 0; i < out.clocks.size(); ++i) if (document["clocks"].contains(clock_keys[i])) {
            const auto& row = document["clocks"][clock_keys[i]];
            only(row, {"minimum_mhz", "maximum_mhz"});
            const auto side = [&](const char* name) -> std::optional<uint32_t> {
                const auto found = row.find(name);
                if (found == row.end()) throw std::runtime_error("This Radeon profile is damaged");
                if (found->is_null()) return std::nullopt;
                const int mhz = number(*found, clock_keys[i]);
                if (mhz <= 0 || mhz > 65535) throw std::runtime_error(std::string("This Radeon profile has no usable number for ") + clock_keys[i]);
                return static_cast<uint32_t>(mhz);
            };
            out.clocks[i] = SmuLimits{side("minimum_mhz"), side("maximum_mhz")};
        }
    }
    if (document.contains("regulators")) {
        const auto& part = document["regulators"];
        only(part, {"offsets_mv", "current_scale_percent"});
        if (part.contains("offsets_mv")) {
            only(part["offsets_mv"], {rail_keys[0].second, rail_keys[1].second, rail_keys[2].second, rail_keys[3].second, rail_keys[4].second});
            for (const auto& [rail, key] : rail_keys) if (part["offsets_mv"].contains(key)) out.offsets[rail] = number(part["offsets_mv"][key], key);
        }
        if (part.contains("current_scale_percent")) out.current_scale = number(part["current_scale_percent"], "the current scale");
    }
    if (document.contains("incomplete")) {
        if (!document["incomplete"].is_array()) throw std::runtime_error("This Radeon profile is damaged");
        for (const auto& name : document["incomplete"]) out.incomplete.push_back(text(name));
    }
    if (out.settings.empty() && !out.sets_clocks() && !out.sets_regulators()) throw std::runtime_error("This Radeon profile has no settings");
    return out;
}
std::vector<std::string> radeon_profile_targets(const RadeonProfile& profile) {
    std::vector<std::string> out;
    bool curve = false;
    for (const auto& row : profile.settings) {
        if (!od8::is_fan_curve(row.first)) out.push_back("radeon:" + field_key(row.first));
        else if (!curve) { out.push_back("radeon:fan_curve"); curve = true; } // the points only make sense together
    }
    for (size_t i = 0; i < profile.clocks.size(); ++i) if (profile.clocks[i]) out.push_back(std::string("radeon:") + clock_keys[i]);
    for (const auto& [rail, key] : rail_keys) if (profile.offsets.count(rail)) out.push_back(std::string("radeon:offset:") + key);
    if (profile.current_scale) out.push_back("radeon:current_scale");
    return out;
}
std::string radeon_profile_note(const RadeonProfile& profile) {
    if (!profile.sets_clocks() && !profile.sets_regulators()) return "Without SOCCLK, FCLK and the voltage regulator: they are saved only while Direct access is on";
    std::string missing;
    for (size_t i = 0; i < profile.clocks.size(); ++i) if (!profile.clocks[i]) missing += std::string(missing.empty() ? "" : " and ") + (i ? "FCLK" : "SOCCLK");
    return missing.empty() ? "" : "Without limits for " + missing + ": Druta has not set them since it started";
}
}
