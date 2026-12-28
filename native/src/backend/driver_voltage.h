// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The core voltage offsets of the public P-state table (NvAPI_GPU_Get/SetPstates20). Each P-state has
// one, and the version 2 table has an overvoltage entry for the whole card, the one MSI Afterburner
// moves on Kepler and Maxwell. The driver marks which of them take a request and gives each a range;
// the public interface has no other voltage domain than the core. No generation is assumed.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "backend/gpu.h"
#include "backend/outcome.h"
#include "backend/telemetry.h"

namespace druta::backend {

struct DriverVoltage {
    static constexpr std::uint32_t overvoltage = 16;  // the id beyond P0 to P15
    std::uint32_t id = 0;                             // the P-state number, or overvoltage
    std::uint32_t voltage_uv = 0;                     // what the driver lists for this entry
    std::int32_t offset_uv = 0, minimum_uv = 0, maximum_uv = 0;
    std::int32_t original_uv = 0;                     // what a reset sends: 0, or the present offset where the range excludes 0
};

class DriverVoltages {
public:
    DriverVoltages(Gpu& gpu, Telemetry& telemetry) : gpu_(gpu), telemetry_(telemetry) {}

    // The entries that take a request, or why the table could not be read.
    std::pair<std::vector<DriverVoltage>, std::string> read();
    Outcome set(std::uint32_t id, std::int32_t uv);
    // Every entry with an offset, whoever set it; ok with an empty message when there is none.
    Outcome release_all();

private:
    Gpu& gpu_;
    Telemetry& telemetry_;
    bool listed_ = false;  // this card has shown an entry, so an unreadable table is a failed reset
};

}  // namespace druta::backend
