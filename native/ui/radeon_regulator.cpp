/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "radeon_regulator.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace druta::ui {
namespace {
constexpr uint8_t page_register = 0x00, offset_register = 0x23, identity_register = 0x9A, gain_page = 2, stored_page = 0x2A, original_distance = 0x20;
constexpr uint16_t gain_bits = 0x7FF, offset_bits = 0x1FF;
struct Place { uint8_t chip, offset_page, gain_register; const char* name; OffsetRange range; };
const Place& place(Rail rail) {
    static constexpr Place places[]{
        {0x22, 0, 0x08, "VDDGFX", {-80, 400}}, {0x24, 0, 0x08, "VDDSOC", {-100, 100}}, {0x24, 1, 0x18, "VDDUSR", {-100, 100}},
        {0x26, 0, 0x08, "VMEM", {-150, 145}}, {0x26, 1, 0x18, "VDDCI", {-100, 100}}};
    return places[static_cast<size_t>(rail)];
}
// The identity is two bytes, of which one is the number of the chip: 57 for MP2857, 56 for MP2856.
const char* chip_name(uint16_t identity) {
    for (const int byte : {identity >> 8, identity & 0xFF}) { if (byte == 0x57) return "MP2857"; if (byte == 0x56) return "MP2856"; }
    return nullptr;
}
std::string hex(unsigned value) { char text[16]{}; std::snprintf(text, sizeof(text), "0x%02X", value); return text; }

// SwI2cRequest_t of smu13_driver_if_v13_0_0.h and _v13_0_7.h: bus, speed, address, count, then a byte and its flags each.
constexpr size_t request_size = 52;
constexpr uint8_t flag_stop = 1, flag_restart = 2, flag_write = 4, flag_last_write = flag_write | flag_stop, speed_400k = 2;
using Request = std::array<uint8_t, request_size>;
Request request(uint8_t chip, const std::vector<std::pair<uint8_t, uint8_t>>& bytes) {
    Request out{};
    out[1] = speed_400k; out[2] = static_cast<uint8_t>(chip << 1); out[3] = static_cast<uint8_t>(bytes.size());
    for (size_t i = 0; i < bytes.size(); ++i) { out[4 + 2 * i] = bytes[i].first; out[5 + 2 * i] = bytes[i].second; }
    return out;
}

class SmuRegulatorBus final : public RegulatorBus {
public:
    SmuRegulatorBus(std::shared_ptr<RegisterPort> port, DriverI2cWrite write, std::function<void()> wait)
        : port_(std::move(port)), write_(std::move(write)), wait_(std::move(wait)) {}
    bool read(uint8_t chip, uint8_t page, uint8_t reg, uint16_t& value, std::string& error) override {
        // Two fillings of the buffer that give the same answer: then it came from the chip and not from the buffer.
        std::optional<uint16_t> last[2];
        int refused = 0;
        for (int attempt = 0; attempt < 10 && refused < 2; ++attempt) {
            uint16_t now = 0;
            const int which = attempt & 1;
            const auto outcome = look(chip, page, reg, which ? 0x5A : 0xA5, now, error);
            if (outcome == Outcome::refused) ++refused;
            if (outcome != Outcome::ok) { wait_(); continue; }
            last[which] = now;
            if (last[0] && last[0] == last[1]) { value = now; error.clear(); return true; }
            error = "The voltage regulator gave different answers";
        }
        return false;
    }
    bool write(uint8_t chip, uint8_t page, uint8_t reg, uint16_t value, std::string& error) override {
        // Selects the page and confirms it: the same register of another page is something else.
        uint16_t selected = 0;
        if (!read(chip, page, page_register, selected, error)) return false;
        if ((selected & 0xFF) != page) { error = "The voltage regulator did not select its page"; return false; }
        return write_(chip, {reg, static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)}, error);
    }
    void release(uint8_t chip) override {
        std::string error;
        for (int attempt = 0; attempt < 3 && !write_(chip, {page_register, 0}, error); ++attempt) wait_();
    }
private:
    enum class Outcome { ok, missed, refused };
    using Clock = std::chrono::steady_clock;
    std::shared_ptr<RegisterPort> port_;
    DriverI2cWrite write_;
    std::function<void()> wait_;
    std::optional<uint64_t> buffer_;

    struct Mail { uint32_t message = 0, parameter = 0, response = 0; };
    bool mail(Mail& out) const {
        return port_->read(smu_mailbox[0], out.message) && port_->read(smu_mailbox[1], out.parameter) && port_->read(smu_mailbox[2], out.response);
    }
    // The pause lasts 3 ms, so nothing may stop this thread in the middle of it.
    struct Urgent {
        int before = GetThreadPriority(GetCurrentThread());
        Urgent() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); }
        ~Urgent() { SetThreadPriority(GetCurrentThread(), before); }
    };
    Outcome look(uint8_t chip, uint8_t page, uint8_t reg, uint8_t fill, uint16_t& value, std::string& error) {
        const auto made = request(chip, {{page_register, flag_write}, {page, flag_last_write}});
        const auto wanted = request(chip, {{reg, flag_write}, {fill, flag_restart}, {fill, flag_stop}});
        std::atomic<bool> finished{false};
        bool written = false;
        std::string refusal;
        std::thread driver([&] {
            try { written = write_(chip, {page_register, page}, refusal); } catch (...) { refusal = "AMD's driver library failed"; }
            finished = true;
        });
        Outcome outcome = Outcome::missed;
        error = "The pause of AMD's driver was missed";
        {
            const Urgent urgent;
            std::optional<uint32_t> high, low;
            bool running = false;
            Mail now;
            while (!finished) {
                if (!mail(now)) { error = "The registers of this card could not be read"; break; }
                if (now.message != run_table) running = false;
                if (now.response == 1 && now.message == set_address_high) high = now.parameter;
                if (now.response == 1 && now.message == set_address_low) low = now.parameter;
                if (now.message == run_table && now.response == 0) running = true;
                if (!running || now.message != run_table || now.response != 1 || now.parameter != i2c_table) continue;
                if (high && low) buffer_ = (uint64_t{*high} << 32 | *low) & memory_mask;
                outcome = ask(made, wanted, Clock::now(), value, error);
                break;
            }
        }
        driver.join();
        if (!written) { error = refusal; return Outcome::refused; }
        return outcome;
    }
    Outcome ask(const Request& made, const Request& wanted, Clock::time_point start, uint16_t& value, std::string& error) {
        Request seen{};
        if (!buffer_) return Outcome::missed;
        if (!port_->read_memory(*buffer_, seen.data(), seen.size())) { error = "The memory of this card could not be reached"; return Outcome::missed; }
        if (seen != made) { error = "AMD's driver keeps its I2C requests in another place than Druta expects"; return Outcome::missed; }
        if (!port_->write_memory(*buffer_, wanted.data(), wanted.size()) || !port_->read_memory(*buffer_, seen.data(), seen.size()) || seen != wanted) {
            error = "The memory of this card could not be written"; return Outcome::missed;
        }
        Mail now;
        // A third of the pause at most before the request, so that the answer comes inside it.
        if (!mail(now) || now.message != run_table || now.parameter != i2c_table || now.response != 1 || Clock::now() - start > std::chrono::milliseconds(1))
            return Outcome::missed;
        if (!port_->write(smu_mailbox[2], 0) || !port_->write(smu_mailbox[1], i2c_table) || !port_->write(smu_mailbox[0], run_table)) {
            error = "The registers of this card could not be written"; return Outcome::missed;
        }
        do { if (!mail(now)) return Outcome::missed; } while (!now.response && Clock::now() - start < std::chrono::milliseconds(50));
        if (now.message != run_table || now.response != 1) { error = "The power controller refused to read the voltage regulator"; return Outcome::missed; }
        if (!port_->read_memory(*buffer_, seen.data(), seen.size())) { error = "The memory of this card could not be reached"; return Outcome::missed; }
        auto expected = wanted;
        for (const size_t at : {size_t{6}, size_t{8}}) expected[at] = seen[at];
        if (seen != expected) { error = "Another program used the voltage regulators at the same time"; return Outcome::missed; }
        value = static_cast<uint16_t>(seen[6] | seen[8] << 8);
        return Outcome::ok;
    }
};
}
const char* rail_name(Rail rail) { return place(rail).name; }
OffsetRange rail_offset_range(Rail rail) { return place(rail).range; }
int regulator_offset(uint16_t value) {
    const int steps = value & offset_bits;
    return (steps > offset_bits / 2 ? steps - offset_bits - 1 : steps) * regulator_offset_step;
}
uint16_t regulator_offset(uint16_t value, int millivolts) {
    return static_cast<uint16_t>((value & ~offset_bits) | ((millivolts / regulator_offset_step) & offset_bits));
}
uint16_t regulator_gain(uint16_t original, int percent) {
    const int gain = std::max(1, (original & gain_bits) * 100 / std::max(1, percent));
    return static_cast<uint16_t>((original & ~gain_bits) | std::min<int>(gain, gain_bits));
}
int regulator_scale(uint16_t original, uint16_t now) {
    const int gain = now & gain_bits;
    return gain ? ((original & gain_bits) * 100 + gain / 2) / gain : 0;
}
std::unique_ptr<RegulatorBus> create_regulator_bus(std::shared_ptr<RegisterPort> port, DriverI2cWrite write, std::function<void()> wait) {
    return std::make_unique<SmuRegulatorBus>(std::move(port), std::move(write), std::move(wait));
}

RadeonRegulators::RadeonRegulators(std::unique_ptr<RegulatorBus> bus) : bus_(std::move(bus)) {}
bool RadeonRegulators::probe(std::string& error) {
    std::string missing;
    error.clear(); known_.clear(); chips_.clear();
    for (const Rail rail : radeon_rails) {
        const auto chip = place(rail).chip;
        if (known_.count(chip) || missing.find(hex(chip)) != std::string::npos) continue;
        uint16_t identity = 0;
        std::string why;
        const bool answered = bus_->read(chip, 0, identity_register, identity, why);
        bus_->release(chip);
        const char* name = answered ? chip_name(identity) : nullptr;
        if (!name) {
            missing += (missing.empty() ? "" : "; ") + hex(chip) + ": " + (answered ? "a chip that Druta does not know (" + hex(identity) + ")" : why);
            continue;
        }
        known_[chip] = identity;
        chips_ += (chips_.empty() ? "" : ", ") + std::string(name) + " (" + hex(chip) + ")";
    }
    if (!missing.empty()) error = "Voltage regulator " + missing;
    return !known_.empty();
}
RegulatorRegisters RadeonRegulators::read(std::string& error) {
    RegulatorRegisters out;
    error.clear();
    const auto one = [&](Rail rail, uint8_t page, uint8_t reg, std::optional<uint16_t>& target) {
        uint16_t value = 0;
        std::string why;
        // All ones is what the bus gives when no chip drives it.
        if (bus_->read(place(rail).chip, page, reg, value, why) && value != 0xFFFF) target = value;
        else if (error.empty()) error = std::string(place(rail).name) + ": " + (why.empty() ? "the voltage regulator gave no value" : why);
    };
    for (const Rail rail : radeon_rails) {
        const auto& at = place(rail);
        if (!known_.count(at.chip)) continue;
        auto& row = out[static_cast<size_t>(rail)];
        one(rail, at.offset_page, offset_register, row.offset);
        one(rail, gain_page, at.gain_register, row.gain);
        if (row.gain && !(*row.gain & gain_bits)) row.gain.reset(); // nothing to scale
        if (!row.gain) continue;
        one(rail, stored_page, at.gain_register, row.stored_gain);
        one(rail, stored_page, static_cast<uint8_t>(at.gain_register + original_distance), row.original_gain);
        // The same register has other fields too: a copy of it agrees in them. The gain of a changed card is the lower one.
        const auto copy = [&](const std::optional<uint16_t>& value) { return value && (*value & ~gain_bits) == (*row.gain & ~gain_bits) && (*value & gain_bits); };
        if (!copy(row.stored_gain)) row.stored_gain.reset();
        if (row.original_gain && (!copy(row.original_gain) || *row.original_gain < *row.gain)) {
            row.original_gain.reset();
            if (error.empty()) error = std::string(at.name) + ": the chip has no copy of its original current gain, so Druta cannot tell how far it is changed";
        }
    }
    for (const auto& chip : known_) bus_->release(chip.first);
    return out;
}
RadeonRegulators::Reply RadeonRegulators::set(uint8_t chip, uint8_t page, uint8_t reg, uint16_t value) {
    Reply out;
    uint16_t now = 0;
    const auto known = known_.find(chip);
    // The chip is asked again who it is before each write.
    if (known == known_.end()) out.error = "This voltage regulator was not identified";
    else if (bus_->read(chip, 0, identity_register, now, out.error)) {
        if (now != known->second) out.error = "The voltage regulator answers with another identity than before";
        else {
            out.sent = bus_->write(chip, page, reg, value, out.error);
            if (out.sent && bus_->read(chip, page, reg, now, out.error)) {
                out.ok = now == value;
                if (!out.ok) out.error = "The voltage regulator has " + hex(now) + " instead of " + hex(value);
            }
        }
    }
    bus_->release(chip);
    return out;
}
RadeonRegulators::Reply RadeonRegulators::set_offset(Rail rail, uint16_t value) { return set(place(rail).chip, place(rail).offset_page, offset_register, value); }
RadeonRegulators::Reply RadeonRegulators::set_gain(Rail rail, uint16_t value) { return set(place(rail).chip, gain_page, place(rail).gain_register, value); }
}
