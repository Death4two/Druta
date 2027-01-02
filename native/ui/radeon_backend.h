/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AMD Radeon cards behind the same backend interface as the NVIDIA ones. */
#pragma once
#include "backend.h"
#include "radeon_adl.h"
#include "radeon_smu.h"
#include "radeon_regulator.h"
#include <array>

namespace druta::ui {
struct RadeonClock {
    SmuClock clock = SmuClock::soc;
    std::optional<SmuRange> range;
    // What Druta last asked for. Unset: unknown, for the firmware gives no limit back.
    std::optional<SmuLimits> requested;
    std::optional<SmuRange> took;          // the clocks that the firmware answered with
};
// A rail of the voltage regulators. Unset: this card does not have it, or it was never read.
struct RadeonRail {
    std::optional<int> offset;  // mV
    std::optional<uint16_t> gain, original_gain, stored_gain;
};
// What a Radeon card offers, beside the common telemetry of LiveData.
struct RadeonData {
    std::optional<int> family;
    bool tuning = false;       // settings has the fields of this card, and they may be written
    bool tunable() const { return tuning || clocks_offered; } // there is something to save in a profile
    bool stale = false;        // the last read failed: settings is the one before it
    std::string note;          // why there is no tuning, or why the settings are old
    RadeonSettings settings;
    RadeonSensors sensors;
    // The SOCCLK and FCLK limits: offered to this chip family, ready once the user started the register driver.
    bool clocks_offered = false, clocks_ready = false;
    std::string clocks_note, firmware;
    std::array<RadeonClock, 2> clocks{{{SmuClock::soc, {}, {}, {}}, {SmuClock::fabric, {}, {}, {}}}};
    // The voltage regulators, reached through the same register driver.
    bool regulators_ready = false;
    std::string regulators_note, regulator_chips;
    std::array<RadeonRail, radeon_rails.size()> rails{};
    // How much less current the regulators report than the card was made with, in per cent. Unset: the chips do not tell.
    std::optional<int> current_scale() const;
    std::optional<int> stored_scale() const; // the same after a power cut
};
struct RadeonRequest {
    std::vector<RadeonChange> changes;     // radeon_apply
    SmuClock clock = SmuClock::soc;        // radeon_clock_limits
    SmuLimits limits;
    std::vector<std::pair<Rail, int>> offsets; // radeon_regulator: mV
    std::optional<int> current_scale;          // radeon_regulator: per cent
};
// What the backend needs from Windows, replaced in tests.
struct RadeonHost {
    AdlResolve adl;
    std::function<std::unique_ptr<RegisterPort>(const RadeonAdapter&, std::string& error)> registers;
    std::function<void()> wait;
    std::function<bool()> administrator;
};
RadeonHost system_radeon_host();
std::unique_ptr<IBackend> create_radeon_backend(RadeonHost host);
// One backend for every card of the PC: a slot of the Radeon list goes to radeon, every other one to nvidia.
std::unique_ptr<IBackend> create_gpu_backend(std::unique_ptr<IBackend> nvidia, std::unique_ptr<IBackend> radeon);
}
