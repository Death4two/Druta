// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend/driver_voltage.h"

#include <algorithm>
#include <cstdio>
#include <optional>

#include "backend/nvapi.h"
#include "backend/structs.h"

namespace druta::backend {
namespace {
using HandlePtrFn = int(DRUTA_CDECL*)(void*, void*);
constexpr std::uint32_t kPstates20Set = 0x0F4DAE6B, kCoreDomain = 0;
// A driver may round to the regulator's step; no step of these generations is larger than this.
constexpr std::int64_t kRoundingUv = 12500;

std::string mv(std::int64_t uv) {
    char text[32];
    std::snprintf(text, sizeof text, "%+.2f mV", static_cast<double>(uv) / 1000.0);
    return text;
}
std::string label(std::uint32_t id) {
    return id == DriverVoltage::overvoltage ? "core overvoltage" : "P" + std::to_string(id) + " core voltage offset";
}
}  // namespace

std::pair<std::vector<DriverVoltage>, std::string> DriverVoltages::read() {
    std::vector<DriverVoltage> out;
    if (!gpu_.nvapi.ok || !gpu_.nvapi.interface(kPstates20Set)) return {out, "the driver does not expose the P-state setter"};
    std::string error;
    const auto info = telemetry_.read_pstates20(error);
    if (!info) return {out, error};
    const auto take = [&](std::uint32_t id, const Pstate20Voltage* rows, std::uint32_t count) {
        const Pstate20Voltage* core = nullptr;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (rows[i].domain != kCoreDomain) continue;
            if (core) return;  // ambiguous
            core = &rows[i];
        }
        if (!core || !(core->flags & 1) || core->delta.minimum >= core->delta.maximum) return;
        const auto changed = originals_.find(id);
        out.push_back({id, core->voltage_uv, core->delta.value, core->delta.minimum, core->delta.maximum,
                       changed == originals_.end() ? core->delta.value : changed->second});
    };
    std::uint32_t seen = 0;
    for (std::uint32_t i = 0; i < info->table.num_pstates; ++i) {
        const auto& state = info->table.pstates[i];
        if (state.pstate > 15 || (seen >> state.pstate & 1)) return {{}, "the P-state table lists a state twice"};
        seen |= 1u << state.pstate;
        take(state.pstate, state.voltages, info->table.num_voltages);
    }
    if (info->v2) take(DriverVoltage::overvoltage, info->table.ov_voltages, info->table.num_ov_voltages);
    return {out, {}};
}

Outcome DriverVoltages::set(std::uint32_t id, std::int32_t uv) {
    const std::string name = label(id);
    const auto entry = [&](std::string& why) -> std::optional<DriverVoltage> {
        const auto [rows, error] = read();
        why = error;
        for (const auto& row : rows) if (row.id == id) return row;
        if (why.empty()) why = "the driver takes no request for the " + name;
        return std::nullopt;
    };
    std::string why;
    if (!gpu_.pairing_error.empty()) return {false, gpu_.pairing_error};
    const auto before = entry(why);
    if (!before) return {false, why};
    if (uv < before->minimum_uv || uv > before->maximum_uv)
        return {false, name + " must be between " + mv(before->minimum_uv) + " and " + mv(before->maximum_uv)};
    if (uv == before->offset_uv) return {true, name + " already is " + mv(uv)};
    std::string error;
    const auto layout = telemetry_.read_pstates20(error);
    if (!layout) return {false, error};
    // Only the one voltage row: an entry that is not in the request stays as it is.
    const auto send = [&](std::int32_t value) {
        const auto fill = [&](auto& table) {
            table.version = layout->table.version;
            table.num_pstates = 1;
            table.num_voltages = 1;
            table.pstates[0].pstate = id;
            table.pstates[0].voltages[0].domain = kCoreDomain;
            table.pstates[0].voltages[0].delta.value = value;
        };
        Pstates20V2 v2{};
        Pstates20V1 v1{};
        if (id == DriverVoltage::overvoltage) {
            v2.version = layout->table.version;
            v2.num_ov_voltages = 1;
            v2.ov_voltages[0].domain = kCoreDomain;
            v2.ov_voltages[0].delta.value = value;
        } else if (layout->v2) fill(v2);
        else fill(v1);
        void* request = layout->v2 ? static_cast<void*>(&v2) : static_cast<void*>(&v1);
        return gpu_.nvapi.get<HandlePtrFn>(kPstates20Set)(gpu_.nvapi.gpu, request);
    };
    originals_.emplace(id, before->offset_uv);
    const int status = send(uv);
    const auto after = entry(why);
    const auto settle = [&](std::int32_t now) { if (now == originals_.at(id)) originals_.erase(id); };
    if (!after) return {false, name + " was sent, but could not be read back: " + why};
    settle(after->offset_uv);
    if (status != 0) return {false, name + " failed: NVAPI status " + std::to_string(status)};
    if (after->offset_uv == uv) return {true, name + " set to " + mv(uv)};
    if (after->offset_uv != before->offset_uv && std::abs(std::int64_t(after->offset_uv) - uv) < kRoundingUv)
        return {true, name + " set to " + mv(after->offset_uv) + " (requested " + mv(uv) + ")"};
    if (after->offset_uv == before->offset_uv) return {false, "the driver kept the " + name + " at " + mv(before->offset_uv)};
    // Neither the old nor the requested value: put the old one back.
    originals_.emplace(id, before->offset_uv);
    send(before->offset_uv);
    const auto restored = entry(why);
    if (restored) settle(restored->offset_uv);
    return {false, "the driver stored " + mv(after->offset_uv) + " for the " + name +
                       (restored && restored->offset_uv == before->offset_uv ? "; the previous value is back" : "; the previous value could not be restored")};
}

Outcome DriverVoltages::release_all() {
    if (originals_.empty()) return {true, {}};
    std::string message;
    bool ok = true;
    for (const auto& [id, value] : std::map<std::uint32_t, std::int32_t>(originals_)) {
        const Outcome one = set(id, value);
        ok = ok && one.ok;
        message += (message.empty() ? "" : "; ") + one.message;
    }
    return {ok, message};
}

}  // namespace druta::backend
