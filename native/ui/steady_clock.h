// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "process_owner.h"
#include <drutacore/drutacore.h>
#include <optional>
#include <string>
#include <vector>

namespace druta::ui {
// "Keep clock steady" beside Boost Lock+. The clock follows the voltage that the core gets, which
// dips under load. A flat top of the V/F curve gives the same clock at every voltage of that dip,
// and a floor under the core voltage, at the held point, keeps the card from settling at the lowest
// voltage of the flat part, where nothing would be left for the dip.
struct SteadyPlan {
    // Raw curve requests, and the clock with the prior one. 0 in a plan that was read from a record.
    struct Point { std::int64_t idx = 0, prior_khz = 0, written_khz = 0; double prior_mhz = 0; };
    std::vector<Point> points;                            // the points that are lowered or raised
    std::int32_t floor_prior_uv = 0, floor_written_uv = 0;  // raw request of the NVVDD vmin field
    std::uint32_t hold_uv = 0;
    double from_mv = 0, mhz = 0;  // the flat part starts here and has this clock
};
// The clock of the flat part is that of the highest point at least this far below the held one.
inline constexpr double steady_reserve_mv = 15;
// Points down to this far below the held one are raised to that clock. Under load the card takes its
// clock from about 20 mV below the held point, which was just past the edge of the flat part.
inline constexpr double steady_reach_mv = 32;
// floor_prior_uv and vmin_mv: the request and the voltage of the floor now. nullopt with the reason.
std::optional<SteadyPlan> plan_steady(const std::vector<dc_vf_point>& points, std::uint32_t freq_div, std::uint32_t step_khz,
                                      std::int64_t max_abs_delta_khz, double hold_mv, std::int32_t floor_prior_uv,
                                      double vmin_mv, std::string& why);
// The plan again, moved by the steps that the evaluated curve is off after it was written: once a point
// has an offset, the driver may round its clock to the step beside the expected one. nullopt when it
// cannot be moved, or when nothing is off by a whole step.
std::optional<SteadyPlan> correct_steady(const SteadyPlan& written, const std::vector<dc_vf_point>& points, std::uint32_t freq_div,
                                         std::uint32_t step_khz, std::int64_t max_abs_delta_khz);

// The curve and the floor outlive the process, and so does the hold. While they are on the card, one
// file per GPU says what was there before, so that the next start can take them off after a crash.
class SteadyRecords {
public:
    explicit SteadyRecords(std::filesystem::path directory = local_state_directory() / L"steady-clock-active",
                           ProcessQueries processes = windows_processes())
        : directory_(std::move(directory)), processes_(std::move(processes)) {}
    enum class State { missing, own, running, left_behind, unreadable };
    struct Found { State state = State::missing; SteadyPlan plan; };
    std::filesystem::path path(const std::string& uuid) const;
    Found read(const std::string& uuid) const;
    void write(const std::string& uuid, const SteadyPlan&);  // throws; never replaces a record of another window
    void clear(const std::string& uuid);                     // own, or one that read() called left_behind
private:
    std::filesystem::path directory_;
    ProcessQueries processes_;
};

// The setting, for the next start.
bool load_steady_setting(const std::filesystem::path&);
void save_steady_setting(const std::filesystem::path&, bool enabled);  // throws
}
