// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The board power limit in percent (NVAPI client power policies), as older tuning programs set it.
// For cards whose driver gives no limit in watts. The range and the default come from the driver;
// no generation is assumed.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "backend/gpu.h"
#include "backend/outcome.h"

namespace druta::backend {

struct PowerTarget {  // thousandths of a percent
    std::uint32_t current = 0, minimum = 0, original = 0, maximum = 0;
};

class PowerTargets {
public:
    explicit PowerTargets(Gpu& gpu) : gpu_(gpu) {}

    // No value and no reason: the driver answered and lists no adjustable limit.
    std::pair<std::optional<PowerTarget>, std::string> read();
    Outcome set(std::uint32_t pcm);
    // Back to the driver's default; nothing where the card has no such limit.
    std::optional<Outcome> release();

private:
    Gpu& gpu_;
};

}  // namespace druta::backend
