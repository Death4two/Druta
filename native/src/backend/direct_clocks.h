// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Maxwell and older: set one clock to a frequency through NvAPI_GPU_SetClocks (0x6F151055).
// Read from 391.35, never run on such a card: nvapi64.dll (0x18017D620) takes the private clock
// structure's first 32 {kHz, flags} pairs and sends each pair whose flags have bit 2, and
// nvlddmkm.sys (RM control 0x20801003) programs it when the chip's programmable mask has the
// clock. That mask is the same on every Kepler and Maxwell chip and leaves UTILS out.
// 342.01 has the same call for Tesla and Fermi (nvapi64.dll 0x1800FBDD0). A clock that a chip
// reports but cannot program, such as HOST on MCP89, is refused by the driver without a change.
// The driver sets clocks itself on a performance-state or boost change, which ends a request.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "backend/gpu.h"
#include "backend/outcome.h"
#include "backend/telemetry.h"

namespace druta::backend {

struct DirectClock {
    std::uint32_t slot = 0;
    const char* name = "";
    std::uint32_t scale = 1;       // 2 where the driver counts twice the frequency
    std::uint32_t khz = 0;         // the programmed value now, at that scale
    std::uint32_t original = 0;    // before this session's request; khz without one
    bool requested = false;        // this session's request is still what the driver has programmed
};

class DirectClocks {
public:
    DirectClocks(Gpu& gpu, Telemetry& telemetry) : gpu_(gpu), telemetry_(telemetry) {}

    // The settable clocks that report a value, or why there are none.
    std::pair<std::vector<DirectClock>, std::string> read();
    Outcome set(std::uint32_t slot, std::uint32_t khz);
    // Program the original value again, unless the driver has already changed the clock.
    Outcome release(std::uint32_t slot);
    // Every request still in force; ok with an empty message when there is none.
    Outcome release_all();

private:
    // stored 0: asked was sent, but not read back yet; the clock read before then.
    struct Request { std::uint32_t original, stored, asked, before; };
    std::string unavailable();
    int send(std::uint32_t slot, std::uint32_t khz);

    Gpu& gpu_;
    Telemetry& telemetry_;
    std::map<std::uint32_t, Request> requests_;
};

}  // namespace druta::backend
