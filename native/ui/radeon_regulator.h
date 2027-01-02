/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The voltage regulators of discrete RDNA 3 cards: MP2857 and MP2856 from MPS, on the I2C bus of the card's
 * power controller (SMU). An offset in the regulator is added to the voltage that the controller asks for, and a
 * smaller current gain makes it report less current, so that the card's own power and current limits come later.
 * Neither needs the power table that AMD signs. Chips, registers and encodings follow fpsflow's
 * power_limit_removal scripts for Linux (GPL-3.0); the way to the bus on Windows was read from AMD's driver.
 *
 * The chips keep a copy of their original gains, which tells what a card had before any program changed it. Druta
 * writes the working registers only, never the chip's storage: after a power cut the chip has its stored values. */
#pragma once
#include "radeon_smu.h"
#include <array>
#include <map>
#include <memory>
#include <vector>

namespace druta::ui {
enum class Rail { core, soc, usr, memory, vddci };
constexpr std::array<Rail, 5> radeon_rails{Rail::core, Rail::soc, Rail::usr, Rail::memory, Rail::vddci};
const char* rail_name(Rail rail);
struct OffsetRange { int low = 0, high = 0; };      // mV, in steps of 5: the limits of fpsflow's scripts
OffsetRange rail_offset_range(Rail rail);
constexpr int regulator_offset_step = 5;            // mV
constexpr int regulator_scale_low = 100, regulator_scale_high = 400; // per cent

// The registers of a rail. Unset: this card does not have it, or it could not be read.
struct RailRegisters {
    std::optional<uint16_t> offset, gain;
    std::optional<uint16_t> original_gain; // the chip's copy of the gain that the card was made with
    std::optional<uint16_t> stored_gain;   // what the chip has after a power cut
};
using RegulatorRegisters = std::array<RailRegisters, radeon_rails.size()>;
int regulator_offset(uint16_t value);                       // mV
uint16_t regulator_offset(uint16_t value, int millivolts);  // value with this offset; the other bits stay
// The gain that makes the chip report 100/percent of the current that it reports with the original one.
uint16_t regulator_gain(uint16_t original, int percent);
int regulator_scale(uint16_t original, uint16_t now);       // per cent

class RegulatorBus {
public:
    virtual ~RegulatorBus() = default;
    virtual bool read(uint8_t chip, uint8_t page, uint8_t reg, uint16_t& value, std::string& error) = 0;
    virtual bool write(uint8_t chip, uint8_t page, uint8_t reg, uint16_t value, std::string& error) = 0;
    // Page 0 is what the chip has selected without Druta.
    virtual void release(uint8_t chip) = 0;
};
// One I2C write that ends with a stop, through AMD's driver. False: the driver or the chip refused it.
using DriverI2cWrite = std::function<bool(uint8_t chip, const std::vector<uint8_t>& bytes, std::string& error)>;
// The driver sends writes, but its reads cannot name a register. Druta reads inside the pause that the driver makes
// after each write, while it holds its own lock: it puts the read into the driver's request buffer and lets the
// firmware run that once more. The buffer is used only while it holds exactly the request that Druta just made.
std::unique_ptr<RegulatorBus> create_regulator_bus(std::shared_ptr<RegisterPort> port, DriverI2cWrite write, std::function<void()> wait);

class RadeonRegulators {
public:
    explicit RadeonRegulators(std::unique_ptr<RegulatorBus> bus);
    // Which chips answer with a known identity. Changes no setting. error: also set when only some of them do.
    bool probe(std::string& error);
    const std::string& chips() const { return chips_; }
    // Registers that could not be read stay unset, and error says why.
    RegulatorRegisters read(std::string& error);
    // sent: the chip may have the value. ok: it was read back.
    struct Reply { bool ok = false, sent = false; std::string error; };
    Reply set_offset(Rail rail, uint16_t value);
    Reply set_gain(Rail rail, uint16_t value);
private:
    std::unique_ptr<RegulatorBus> bus_;
    std::map<uint8_t, uint16_t> known_; // identity by chip
    std::string chips_;
    Reply set(uint8_t chip, uint8_t page, uint8_t reg, uint16_t value);
};
}
