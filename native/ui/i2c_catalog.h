/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "i2c_driver.h"
#include <array>
#include <optional>
namespace druta::ui {
inline constexpr std::array<const char*, 13> i2c_family_names{{
    "Unknown -- Full Scan", "Nuvoton NCT3933U", "NCP4206", "uPI uP9512R",
    "EVGA iCX", "MPS MP2888A", "MPS MP29816",
    "EVGA Classified (GTX 500-900)", "Galax / KFA2 HOF", "CHL8318 / MSI Lightning", "Volterra VT1165 (GTX 200)",
    "EVGA K|NGP|N RTX 2080 Ti", "ASUS ROG / uP9505 / IR35217"}};
// The family to search first, from the board maker in the BIOS. A guess: the scan still tests the chips.
I2cFamily i2c_family_for_board(uint32_t subsystem, uint32_t device, std::optional<uint32_t> architecture);
inline const char* i2c_family_name(I2cFamily family) {
    const auto index = static_cast<size_t>(family);
    return index < i2c_family_names.size() ? i2c_family_names[index] : "Unknown controller";
}
}
