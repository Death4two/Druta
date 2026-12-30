// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "steady_clock.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace druta::ui {
std::optional<SteadyPlan> plan_steady(const std::vector<dc_vf_point>& points, std::uint32_t freq_div, std::uint32_t step_khz,
                                      std::int64_t max_abs_delta_khz, double hold_mv, std::int32_t floor_prior_uv,
                                      double vmin_mv, std::string& why) {
    if (!freq_div || !step_khz || max_abs_delta_khz <= 0) { why = "the curve's clock grid or offset range cannot be read"; return {}; }
    if (!std::isfinite(vmin_mv) || vmin_mv <= 0) { why = "the lowest core voltage cannot be read"; return {}; }
    const dc_vf_point* base = nullptr;
    for (const auto& p : points)
        if (p.volt_mv > 0 && p.freq_mhz > 0 && p.volt_mv <= hold_mv - steady_reserve_mv && (!base || p.volt_mv > base->volt_mv)) base = &p;
    if (!base) { why = "the curve has no point far enough below the held one"; return {}; }
    SteadyPlan plan;
    plan.hold_uv = static_cast<std::uint32_t>(std::llround(hold_mv * 1000));
    plan.from_mv = base->volt_mv;
    plan.mhz = base->freq_mhz;
    for (const auto& p : points) {
        const bool below = p.volt_mv < base->volt_mv;
        if (p.idx == base->idx || p.freq_mhz <= 0 || (below && p.volt_mv < hold_mv - steady_reach_mv)) continue;
        // The curve is read in whole MHz, its clocks are steps of the grid.
        const auto steps = std::llround((p.freq_mhz - base->freq_mhz) * 1000 / step_khz);
        if (below) plan.from_mv = std::min(plan.from_mv, p.volt_mv);
        if (!steps || (!below && steps < 0)) continue;
        const auto written = std::int64_t{p.delta_khz} - steps * step_khz * freq_div;
        if (std::abs(written) > max_abs_delta_khz) { why = "the curve cannot be changed far enough"; return {}; }
        plan.points.push_back({p.idx, p.delta_khz, written, p.freq_mhz});
    }
    const auto raise_uv = std::llround((hold_mv - vmin_mv) * 1000);
    plan.floor_prior_uv = floor_prior_uv;
    plan.floor_written_uv = static_cast<std::int32_t>(floor_prior_uv + (raise_uv > 0 ? raise_uv : 0));
    return plan;
}
std::optional<SteadyPlan> correct_steady(const SteadyPlan& written, const std::vector<dc_vf_point>& points, std::uint32_t freq_div,
                                         std::uint32_t step_khz, std::int64_t max_abs_delta_khz) {
    if (!freq_div || !step_khz) return {};
    auto plan = written;
    bool moved = false;
    for (const auto& p : points) {
        if (p.volt_mv < plan.from_mv || p.freq_mhz <= 0) continue;
        const auto steps = std::llround((p.freq_mhz - plan.mhz) * 1000 / step_khz);
        if (!steps) continue;
        auto row = std::find_if(plan.points.begin(), plan.points.end(), [&](const auto& q) { return q.idx == p.idx; });
        if (row == plan.points.end()) row = plan.points.insert(row, {p.idx, p.delta_khz, p.delta_khz, p.freq_mhz});
        row->written_khz -= steps * step_khz * freq_div;
        if (std::abs(row->written_khz) > max_abs_delta_khz) return {};
        moved = true;
    }
    if (!moved) return {};
    return plan;
}

std::filesystem::path SteadyRecords::path(const std::string& uuid) const {
    auto name = uuid;
    for (auto& c : name)
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '.' || c == '-')) c = '_';
    return directory_ / (name + ".json");
}
SteadyRecords::Found SteadyRecords::read(const std::string& uuid) const {
    Found found;
    try {
        const auto record = read_state_file(path(uuid));
        if (!record) return found;
        found.state = State::unreadable;
        if (record->at("version") != 1) return found;
        auto& plan = found.plan;
        plan.hold_uv = record->at("hold_uv").get<std::uint32_t>();
        plan.floor_prior_uv = record->at("floor_uv").at("prior").get<std::int32_t>();
        plan.floor_written_uv = record->at("floor_uv").at("written").get<std::int32_t>();
        for (const auto& p : record->at("curve_khz"))
            plan.points.push_back({p.at("point").get<std::int64_t>(), p.at("prior").get<std::int64_t>(), p.at("written").get<std::int64_t>()});
        const auto owner = owner_state(record->value("owner", ProfileJson{}), processes_);
        found.state = owner == OwnerState::self ? State::own : owner == OwnerState::alive ? State::running : State::left_behind;
    } catch (const std::exception&) { found.state = State::unreadable; }
    return found;
}
void SteadyRecords::write(const std::string& uuid, const SteadyPlan& plan) {
    const auto existing = read(uuid).state;
    if (existing == State::running) throw std::runtime_error("another Druta window keeps this card's clock steady");
    if (existing == State::left_behind) throw std::runtime_error("what an earlier Druta session left on this card must be removed first");
    if (existing == State::unreadable) throw std::runtime_error("the record of an earlier session cannot be read: " + path(uuid).u8string());
    ProfileJson curve = ProfileJson::array();
    for (const auto& p : plan.points) curve.push_back({{"point", p.idx}, {"prior", p.prior_khz}, {"written", p.written_khz}});
    const ProfileJson record{{"version", 1}, {"owner", current_owner(processes_)}, {"hold_uv", plan.hold_uv},
                             {"floor_uv", {{"prior", plan.floor_prior_uv}, {"written", plan.floor_written_uv}}}, {"curve_khz", std::move(curve)}};
    write_state_file(path(uuid), record.dump(2), existing == State::missing);
}
void SteadyRecords::clear(const std::string& uuid) {
    const auto state = read(uuid).state;
    std::error_code ignored;  // a record that stays matches nothing on the card and is judged at the next start
    if (state == State::own || state == State::left_behind) std::filesystem::remove(path(uuid), ignored);
}

bool load_steady_setting(const std::filesystem::path& path) {
    try {
        const auto document = read_state_file(path);
        return document && document->value("enabled", false);
    } catch (const std::exception&) { return false; }
}
void save_steady_setting(const std::filesystem::path& path, bool enabled) {
    write_state_file(path, ProfileJson{{"version", 1}, {"enabled", enabled}}.dump(2));
}
}
