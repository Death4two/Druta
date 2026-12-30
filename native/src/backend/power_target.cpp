// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend/power_target.h"

#include <cstdio>

#include "backend/nvapi.h"
#include "backend/structs.h"

namespace druta::backend {
namespace {
using HandlePtrFn = int(DRUTA_CDECL*)(void*, void*);
constexpr std::uint32_t kStatusGet = 0x70916171, kStatusSet = 0xAD95F5ED, kInfoVersion = 0x100B8, kStatusVersion = 0x10048;
// The driver keeps the limit in milliwatts as well and may round to them.
constexpr std::uint32_t kRounding = 500;

std::string percent(std::uint32_t pcm) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f %%", pcm / 1000.0);
    return text;
}
// The board's own entry; a second one would leave open which is meant.
template <class Table>
const auto* board_entry(const Table& table) {
    const auto* found = &table.entries[0];
    int matches = 0;
    for (unsigned i = 0; i < table.count; ++i)
        if (table.entries[i].pstate == 0) found = &table.entries[i], ++matches;
    return matches == 1 ? found : nullptr;
}
}  // namespace

std::pair<std::optional<PowerTarget>, std::string> PowerTargets::read() {
    if (!gpu_.nvapi.ok || !gpu_.nvapi.interface(nvapi_id::PowerPolInfo) || !gpu_.nvapi.interface(kStatusGet) ||
        !gpu_.nvapi.interface(kStatusSet))
        return {};
    PwrPolInfo info{};
    info.version = kInfoVersion;
    if (const int status = gpu_.nvapi.get<HandlePtrFn>(nvapi_id::PowerPolInfo)(gpu_.nvapi.gpu, &info)) {
        // Not supported, not implemented, or another structure: this card has no such limit. Anything else may pass.
        if (status == -104 || status == -3 || status == -9) return {};
        return {std::nullopt, "power limit range unreadable: NVAPI status " + std::to_string(status)};
    }
    if (info.version != kInfoVersion || info.count > 4) return {std::nullopt, "unknown power limit table"};
    if (!info.valid || !info.count) return {};
    const PwrPolInfoEntry* range = board_entry(info);
    if (!range || range->min_pcm >= range->max_pcm || range->def_pcm < range->min_pcm || range->def_pcm > range->max_pcm) return {};
    PwrPolStatus now{};
    now.version = kStatusVersion;
    if (const int status = gpu_.nvapi.get<HandlePtrFn>(kStatusGet)(gpu_.nvapi.gpu, &now))
        return {std::nullopt, "power limit unreadable: NVAPI status " + std::to_string(status)};
    if (now.version != kStatusVersion || now.count > 4) return {std::nullopt, "unknown power limit table"};
    const PwrPolStatusEntry* entry = now.count ? board_entry(now) : nullptr;
    if (!entry || !entry->target_pcm) return {std::nullopt, "the driver reports no present power limit"};
    return {PowerTarget{entry->target_pcm, range->min_pcm, range->def_pcm, range->max_pcm}, {}};
}

Outcome PowerTargets::set(std::uint32_t pcm) {
    if (!gpu_.pairing_error.empty()) return {false, gpu_.pairing_error};
    const auto [before, error] = read();
    if (!before) return {false, error.empty() ? "this card has no adjustable power limit" : error};
    if (pcm < before->minimum || pcm > before->maximum)
        return {false, "power limit must be between " + percent(before->minimum) + " and " + percent(before->maximum)};
    if (pcm == before->current) return {true, "power limit already is " + percent(pcm)};
    const auto send = [&](std::uint32_t value) {
        PwrPolStatus request{};
        request.version = kStatusVersion;
        request.count = 1;
        request.entries[0].target_pcm = value;  // flags 0: the value is the percent, not milliwatts
        return gpu_.nvapi.get<HandlePtrFn>(kStatusSet)(gpu_.nvapi.gpu, &request);
    };
    const int status = send(pcm);
    const auto [after, why] = read();
    if (!after) return {false, "the power limit was sent, but could not be read back: " + why};
    if (after->current == pcm) return status ? Outcome{false, "power limit failed: NVAPI status " + std::to_string(status)}
                                             : Outcome{true, "power limit set to " + percent(pcm)};
    const std::uint32_t apart = after->current > pcm ? after->current - pcm : pcm - after->current;
    if (!status && apart <= kRounding)
        return {true, "power limit set to " + percent(after->current) + " (requested " + percent(pcm) + ")"};
    if (after->current == before->current)
        return {false, status ? "power limit failed: NVAPI status " + std::to_string(status)
                              : "the driver kept the power limit at " + percent(before->current)};
    // Neither the old nor the requested value: put the old one back.
    send(before->current);
    const auto restored = read().first;
    return {false, "the driver stored a power limit of " + percent(after->current) +
                       (restored && restored->current == before->current ? "; the previous value is back"
                                                                         : "; the previous value could not be restored")};
}

std::optional<Outcome> PowerTargets::release() {
    const auto [now, error] = read();
    if (!now) return std::nullopt;
    if (now->current == now->original) return Outcome{true, "power limit already is at its default, " + percent(now->original)};
    return set(now->original);
}

}  // namespace druta::backend
