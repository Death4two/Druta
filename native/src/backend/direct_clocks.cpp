// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend/direct_clocks.h"

#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <optional>

#include "backend/clkdom_names.h"
#include "backend/nvapi.h"
#include "drutacore/clkdom.h"

namespace druta::backend {
namespace {

constexpr std::uint32_t kSetClocks = 0x6F151055, kSelected = 4;
constexpr int kNow = 0;
using SetClocksFn = int(DRUTA_CDECL*)(void*, int, void*);

struct Slot { std::uint32_t slot; const char* name; std::uint32_t scale; };
// Core and memory are left out on Kepler and Maxwell: they have their own controls there.
constexpr Slot kKeplerSlots[] = {{5, "HOST", 1}, {18, "HUB", 2}, {20, "PWR", 1},   {6, "DISP", 1},
                                 {25, "L2", 2},  {16, "XBAR", 2}, {17, "SYS", 2}, {21, "VIDEO", 1}};
// No boost clock moves these two generations inside a performance state, so core and memory are listed too.
// Fermi's shader clock is GPC2 itself, so GPC sets core and shader together.
constexpr Slot kFermiSlots[] = {{15, "GPC", 2},    {4, "MEM", 1},  {5, "HOST", 1}, {18, "HUB", 2},
                                {19, "LEG", 1},    {20, "PWR", 1}, {6, "DISP", 1}, {25, "L2", 2},
                                {16, "XBAR", 2},   {17, "SYS", 2}, {21, "VIDEO", 1}};
constexpr Slot kTeslaSlots[] = {{0, "CORE", 1},   {7, "SHADER", 1}, {4, "MEM", 1},        {5, "HOST", 1},
                                {12, "VIDEO", 1}, {13, "VPS", 1},   {14, "GPU CACHE", 1}, {6, "DISP", 1}};
static_assert(std::size(kFermiSlots) <= DC_DIRECT_CLOCKS_MAX && std::size(kTeslaSlots) <= DC_DIRECT_CLOCKS_MAX);

std::vector<Slot> slots(std::uint32_t arch) {
    if (arch == DC_ARCH_TESLA) return {std::begin(kTeslaSlots), std::end(kTeslaSlots)};
    if (arch == DC_ARCH_FERMI) return {std::begin(kFermiSlots), std::end(kFermiSlots)};
    return {std::begin(kKeplerSlots), std::end(kKeplerSlots)};
}

std::string mhz(std::uint32_t khz, std::uint32_t scale) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f MHz", khz / 1000.0 / scale);
    return text;
}
std::uint32_t distance(std::uint32_t a, std::uint32_t b) { return a > b ? a - b : b - a; }

}  // namespace

std::string DirectClocks::unavailable() {
    Nvapi& a = gpu_.nvapi;
    const auto arch = telemetry_.arch();
    if (!arch || !DC_ARCH_BEFORE_PASCAL(*arch)) return "setting a clock directly is known only on Maxwell and older";
    if (!a.ok || !a.interface(kSetClocks)) return "the driver does not expose the clock setter";
    if (!gpu_.pairing_error.empty()) return gpu_.pairing_error;
    return {};
}

int DirectClocks::send(std::uint32_t slot, std::uint32_t khz) {
    AllClocksPriv request{};
    request.version = nvapi_ver<AllClocksPriv>(2);
    request.w[kPrivABase + kPrivAStride * slot] = khz;
    request.w[kPrivABase + kPrivAStride * slot + 1] = kSelected;
    Nvapi& a = gpu_.nvapi;
    return a.get<SetClocksFn>(kSetClocks)(a.gpu, kNow, &request);
}

std::pair<std::vector<DirectClock>, std::string> DirectClocks::read() {
    if (std::string why = unavailable(); !why.empty()) return {{}, why};
    const auto clocks = telemetry_.priv_clocks();
    if (!clocks) return {{}, "the driver did not report its clocks"};
    std::vector<DirectClock> rows;
    for (const Slot& s : slots(telemetry_.arch().value_or(0))) {
        const std::uint32_t khz = clocks->w[kPrivABase + kPrivAStride * s.slot];
        auto request = requests_.find(s.slot);
        if (request != requests_.end()) {
            Request& sent = request->second;
            // After a failed readback, the next value is ours when the write was refused or came closer.
            // On the way back there is nothing left to keep.
            const bool ours = khz == sent.before || (sent.asked != sent.original &&
                                                     distance(khz, sent.asked) < distance(sent.before, sent.asked));
            if (!sent.stored && khz != sent.original && ours) sent.stored = khz;
            else if (sent.stored != khz) {
                requests_.erase(request);
                request = requests_.end();
            }
        }
        if (!khz) continue;
        const bool requested = request != requests_.end();
        rows.push_back({s.slot, s.name, s.scale, khz, requested ? request->second.original : khz, requested});
    }
    return {std::move(rows), rows.empty() ? "the driver reports none of the settable clocks" : ""};
}

Outcome DirectClocks::set(std::uint32_t slot, std::uint32_t khz) {
    const auto find = [slot](const std::vector<DirectClock>& rows) {
        std::optional<DirectClock> found;
        for (const DirectClock& row : rows)
            if (row.slot == slot) found = row;
        return found;
    };
    const auto [rows, why] = read();
    const auto before = find(rows);
    if (!before) return {false, why.empty() ? "this clock reports no value now" : why};
    if (!khz) return {false, "a clock cannot be set to zero"};
    const std::string label = std::string(before->name) + " ";
    if (before->khz == khz) return {true, label + "is already " + mhz(khz, before->scale) + "; no write needed"};
    // A failed call may still have changed the clock: keep the original until a read says otherwise.
    const int status = send(slot, khz);
    const auto [after_rows, after_why] = read();
    const auto after = find(after_rows);
    requests_[slot] = {before->original, after ? after->khz : after_why.empty() ? khz : 0, khz, before->khz};
    if (status) {
        if (after && after->khz == before->khz && !before->requested) requests_.erase(slot);
        return {false, label + "write failed (status " + std::to_string(status) + ")"};
    }
    if (!after) return {false, label + "was sent, but its readback failed: " + after_why};
    if (after->khz == before->original) requests_.erase(slot);
    const std::string change = label + mhz(before->khz, before->scale) + " -> " + mhz(after->khz, before->scale);
    if (after->khz == khz) return {true, change};
    // Clock dividers have steps, so the driver may land beside the request.
    const std::string asked = " (requested " + mhz(khz, before->scale) + ")";
    if (distance(after->khz, khz) < distance(before->khz, khz)) return {true, change + asked};
    return {false, "the driver accepted the request, but " + label + "reads " + mhz(after->khz, before->scale) + asked};
}

Outcome DirectClocks::release(std::uint32_t slot) {
    const auto [rows, why] = read();
    if (!why.empty() && requests_.count(slot)) return {false, why};
    const auto request = requests_.find(slot);
    if (request == requests_.end()) return {true, "the driver controls this clock; no write needed"};
    const Outcome back = set(slot, request->second.original);
    // The divider may land beside the original; that is as far back as this clock goes.
    if (back.ok) requests_.erase(slot);
    return back;
}

Outcome DirectClocks::release_all() {
    if (requests_.empty()) return {true, ""};
    const auto [rows, why] = read();
    if (!requests_.empty() && !why.empty()) return {false, why};
    Outcome all{true, ""};
    const auto pending = requests_;
    for (const auto& [slot, unused] : pending) {
        const Outcome one = release(slot);
        all.ok = all.ok && one.ok;
        all.message += (all.message.empty() ? "" : "; ") + one.message;
    }
    return all;
}

}  // namespace druta::backend
