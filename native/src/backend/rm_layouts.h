// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Some RM requests have an older, smaller parameter layout besides the one the rest of Druta is
// written for. The resource manager refuses a request whose size is not its own, so the size it
// accepts says which layout it has. Nothing here reads a driver version.
#pragma once

#include <cstdint>
#include <optional>

#include "backend/gdi.h"
#include "backend/gpu.h"

namespace druta::backend {

// Parameters of one older layout and of the same request as Druta reads it.
struct RmLayoutSizes {
    std::uint32_t older = 0, current = 0;
};
std::optional<RmLayoutSizes> rm_older_layout(std::uint32_t command);

// escape_raw for a caller that knows only the current layout. `packet` is the 17 header words and the
// parameters of one request. When the driver refuses a GET for its size, the older layout is sent and
// its reply is returned as the current one: fields without a counterpart read zero, and a row type that
// is not understood keeps its type and nothing else. A SET is sent once, in the layout its GET was
// answered in: the older one is built on a fresh GET, so bytes that are not understood stay as they
// are, and is not issued when the older layout cannot hold the whole request.
EscapeResult escape_request(Gpu& gpu, void* packet, std::uint32_t size, const EscapeFields& fields,
                            const std::optional<LinkedAdapter>& linked = std::nullopt);

}  // namespace druta::backend
