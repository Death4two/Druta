/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AMD Radeon cards through ADL (atiadlxx.dll), the library that AMD's driver installs. Overdrive 8 is its
 * interface for clocks, power, fan and the memory timing preset; PMLog gives the readings.
 * The structures follow AMD's public ADL SDK and the handlers of the driver. */
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace druta::ui {
// Field numbers of Overdrive 8 (ADLOD8SettingId).
namespace od8 {
constexpr int core_max = 0, core_min = 1, memory_max = 8, power_percent = 9, memory_timing = 14, zero_rpm = 15,
    fan_curve = 19, // five points: temperature 19, speed 20, temperature 21, ...
    fan_points = 5, zero_rpm_stop = 35, core_voltage = 37, tdc_percent = 47;
constexpr bool is_fan_curve(int field) { return field >= fan_curve && field < fan_curve + 2 * fan_points; }
}
// Sensor numbers of PMLog (ADLSensorType).
namespace pmlog {
constexpr int core_clock = 1, memory_clock = 2, soc_clock = 3, temp_edge = 8, temp_memory = 9, fan_rpm = 14, fan_percent = 15,
    core_activity = 19, memory_activity = 20, core_voltage = 21, temp_hotspot = 27, bus_speed = 40, bus_lanes = 41,
    fabric_clock = 44, board_power = 73;
}
struct RadeonSetting {
    int low = 0, high = 0, stock = 0, current = 0;
    bool operator==(const RadeonSetting& o) const { return low == o.low && high == o.high && stock == o.stock && current == o.current; }
};
using RadeonSettings = std::map<int, RadeonSetting>; // by od8 field; only what this card offers
struct RadeonChange { int field = 0; std::optional<int> value; }; // unset: the card's default
struct RadeonAdapter {
    int index = -1;              // ADL's adapter number; a card with several outputs has several, this is one of them
    uint32_t bus = 0, device = 0, function = 0;
    std::string slot, name, uuid;
    std::wstring instance;       // the PnP instance of the card
    uint32_t pci_device = 0;
    // The chip family as the driver reports it. Unset: it could not be read.
    std::optional<int> family;
};
// Discrete RDNA 3 (GC 11.0.0, 11.0.2 and 11.0.3): RX 7600 to RX 7900 XTX. Integrated RDNA 3 has other families.
constexpr int family_rdna3 = 145;

using RadeonSensors = std::map<int, int>; // by pmlog number; only what this card reports
struct RadeonWrite { bool ok = false, sent = false; std::string error; };

// Finds an export of ADL by name; called once for "" to ask whether the library loads at all.
using AdlResolve = std::function<void*(const char* name)>;
AdlResolve system_adl();

class RadeonAdl {
public:
    explicit RadeonAdl(AdlResolve resolve);
    ~RadeonAdl();
    RadeonAdl(const RadeonAdl&) = delete;
    RadeonAdl& operator=(const RadeonAdl&) = delete;
    // False: no AMD driver here, which is no error.
    bool present();
    // One entry for each card, ordered by PCI slot.
    bool adapters(std::vector<RadeonAdapter>& out, std::string& error);
    std::string driver_version();
    std::string bios_version(int adapter);
    // False with unsupported: this card or driver has no Overdrive 8. False without it: the read failed and may work later.
    bool settings(int adapter, RadeonSettings& out, bool& unsupported, std::string& error);
    bool sensors(int adapter, RadeonSensors& out, std::string& error);
    // Checks the changes against a fresh read of the card, sends them in one request and compares a new read with them.
    // after: what the card has now, also when the comparison fails.
    RadeonWrite apply(int adapter, const std::vector<RadeonChange>& changes, RadeonSettings& after);
    // One write on the I2C bus of the power controller that has the voltage regulators, ended with a stop.
    // False: the driver does not offer it, or no chip answered at this 7-bit address.
    bool regulator_i2c_write(int adapter, uint8_t chip, const std::vector<uint8_t>& bytes, std::string& error);
private:
    struct Api;
    std::unique_ptr<Api> api_;
    AdlResolve resolve_;
    void* context_ = nullptr;
    bool loaded_ = false;
    bool connect(std::string& error);
    void disconnect();
    // count: how many fields a write has.
    bool settings(int adapter, RadeonSettings& out, int& count, bool& unsupported, std::string& error);
    int read_settings(int adapter, RadeonSettings& out, int& count);
};
// Nothing when the curve is one that the card can take, else what is wrong with it.
std::string radeon_fan_curve_error(const RadeonSettings& settings);
const char* radeon_field_name(int field);
}
