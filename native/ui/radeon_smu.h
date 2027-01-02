/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * SOCCLK and FCLK limits of discrete RDNA 3 cards. AMD's driver has no interface for them: its clock requests
 * carry the core, memory and video clocks only. The firmware of the card's power controller (SMU) takes them
 * through a mailbox of three registers, which the driver itself uses too. Message and clock numbers are those
 * of smu_v13_0_0_ppsmc.h, smu_v13_0_7_ppsmc.h and of AMD's Windows driver.
 *
 * Windows lets only a kernel driver reach the registers: see inpout.h. */
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace druta::ui {
enum class SmuClock : uint32_t { core = 0, soc = 1, memory = 2, fabric = 3 };
const char* smu_clock_name(SmuClock clock);
struct SmuRange { uint32_t low = 0, high = 0; }; // MHz
struct SmuLimits {
    std::optional<uint32_t> low, high; // unset: the card's own choice
    bool operator==(const SmuLimits& o) const { return low == o.low && high == o.high; }
};
// The message, parameter and response registers, by their offset in bytes.
constexpr uint32_t smu_mailbox[]{0x58A08, 0x58A48, 0x58A68};
// The register block of one card: 32-bit registers by their offset in bytes.
class RegisterPort {
public:
    virtual ~RegisterPort() = default;
    virtual bool read(uint32_t offset, uint32_t& value) = 0;
    virtual bool write(uint32_t offset, uint32_t value) = 0;
    // The card's own memory, by its offset in bytes; both are multiples of four. False: not reachable here.
    virtual bool read_memory(uint64_t, void*, size_t) { return false; }
    virtual bool write_memory(uint64_t, const void*, size_t) { return false; }
};
struct SmuReply { bool ok = false, sent = false; uint32_t value = 0; std::string error; SmuRange took; };
class RadeonSmu {
public:
    // wait: a pause of about a millisecond between two looks at the mailbox.
    RadeonSmu(std::shared_ptr<RegisterPort> port, std::function<void()> wait);
    // Whether the mailbox answers; reads the firmware version, changes nothing.
    bool probe(std::string& error);
    const std::string& version() const { return version_; }
    bool range(SmuClock clock, SmuRange& out, std::string& error);
    // Both limits. The firmware answers each with the clock that it took (took): the next one that it can run,
    // and never more than the end of its range, which is in a table that AMD signs. There is no message that reads
    // a limit later. sent: at least one reached the firmware.
    SmuReply set(SmuClock clock, const SmuLimits& limits);
private:
    std::shared_ptr<RegisterPort> port_;
    std::function<void()> wait_;
    std::string version_;
    SmuReply send(uint32_t message, uint32_t parameter);
    SmuReply send_once(uint32_t message, uint32_t parameter, bool& retry);
    bool query(uint32_t message, uint32_t parameter, uint32_t& value, std::string& error);
};

// Messages with which AMD's driver gives a table to the firmware (run_table) or has one written (read_table): first the two
// halves of its address, in the card's memory as its controllers see it, then the number of the table.
constexpr uint32_t set_address_high = 0x0E, set_address_low = 0x0F, read_table = 0x12, run_table = 0x13;
constexpr uint32_t metrics_table = 5, i2c_table = 9;
// That memory starts at a multiple of this.
constexpr uint64_t memory_mask = (uint64_t{1} << 39) - 1;

// The clocks that run now, from the metrics table of the firmware. AMD's driver has that table written for each of its own
// sensor readings but does not pass on every clock. Druta sends nothing for it: it watches where the driver puts the table and reads it there.
struct SmuClocks { int soc = 0, fabric = 0; }; // MHz; 0: not known
class SmuMetrics {
public:
    explicit SmuMetrics(std::shared_ptr<RegisterPort> port) : port_(std::move(port)) {}
    // query: lets the driver read its sensors. temperatures: what it answered, by edge, hotspot and memory; the table has to
    // have the same ones, or it is not that table.
    SmuClocks read(const std::function<void()>& query, const std::function<std::array<std::optional<int>, 3>()>& temperatures);
private:
    std::shared_ptr<RegisterPort> port_;
    std::optional<uint64_t> table_;
};

struct RegisterBlock { uint64_t base = 0, size = 0; };
// The register block that Windows gave to this card, found by its PnP instance and checked against the PCI address.
// memory: the part of the card's own memory that Windows mapped, from its start. Empty if it was not found, which is no error.
bool radeon_register_block(const std::wstring& instance, uint32_t bus, uint32_t device, uint32_t function, RegisterBlock& out, RegisterBlock& memory, std::string& error);
void smu_pause();
}
