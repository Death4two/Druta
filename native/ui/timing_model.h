/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "timings_service.h"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
namespace druta::ui {
// Worker-owned state of the Timings page, published as an immutable snapshot.
struct TimingViewData {
    TimingDriverInfo driver;
    bool available = true; // false: this card has no registers Druta can address
    // The last read that worked. read_error says why the newest one did not;
    // the values then stay on the page.
    TimingSnapshot snapshot;
    std::string read_error;
    std::vector<TimingRequest> initial; // stock: the first values read at P0 since the PC started; empty before
    bool undo_available = false;
    bool keep_applying = false;
    // The result of the last timing action, or of an automatic reapply.
    // revision counts them, so equal texts can be told apart.
    std::string message;
    bool message_ok = false;
    std::uint64_t revision = 0;
};
}
