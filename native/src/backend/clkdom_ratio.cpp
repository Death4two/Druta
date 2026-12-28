// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The clock propagation relation that makes XBAR follow the core clock on
// Blackwell: XBAR = ratio * GPC, with the ratio as unsigned 16.16.
// nvapi64_impl.dll 617.42 checks both version words below and copies the ratio
// of each selected type-0 relation, so a request can name one relation and
// change one dword.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "backend/clkdom.h"
#include "backend/nvapi.h"

namespace druta::backend {
namespace {

using HandlePtrFn = int(DRUTA_CDECL*)(void*, void*);
constexpr std::uint32_t kPropInfoGet = 0xE826E4F0, kPropControlGet = 0xCBFF71D0, kPropControlSet = 0xEF3D20EA;
// Each version word is also the block's whole size: neither fits in the usual 16 bits.
constexpr std::uint32_t kInfoVersion = 0x00015798, kControlVersion = 0x0001075C, kRelations = 255;
constexpr std::uint32_t kInfoMask = 8, kInfoRecords = 0x8E8, kInfoStride = 0x150;
constexpr std::uint32_t kControlMask = 4, kControlRecords = 0x64, kControlStride = 0x108;
static_assert(kInfoRecords + kRelations * kInfoStride == kInfoVersion);
static_assert(kControlRecords + kRelations * kControlStride == kControlVersion);
constexpr std::uint32_t kArchBlackwell = 10, kTypeRatio = 0, kGpc = 0;

using Words = std::vector<std::uint32_t>;
bool selected(const Words& words, std::uint32_t mask, std::uint32_t relation) {
    return (words[mask / 4 + relation / 32] >> (relation % 32)) & 1;
}
std::uint32_t ratio_word(std::uint32_t relation) { return (kControlRecords + relation * kControlStride + 4) / 4; }
std::string percent(std::uint32_t ratio) {
    char text[32];
    std::snprintf(text, sizeof text, "%.2f %%", ratio / 655.36);
    return text;
}

// The driver's own bytes for one relation; an error text when they are not the understood record.
std::string read_control(Nvapi& a, std::uint32_t relation, Words& words) {
    const auto get = a.ok ? a.get<HandlePtrFn>(kPropControlGet) : nullptr;
    if (!get) return "the driver does not expose the clock ratio";
    words.assign(kControlVersion / 4, 0);
    words[0] = kControlVersion;
    words[kControlMask / 4 + relation / 32] = 1u << (relation % 32);
    if (const int status = get(a.gpu, words.data())) return "clock ratio read failed (status " + std::to_string(status) + ")";
    bool echo = words[0] == kControlVersion;
    for (std::uint32_t r = 0; r < kRelations + 1; ++r) echo = echo && selected(words, kControlMask, r) == (r == relation);
    if (!echo) return "the clock ratio block did not echo its version and requested relation";
    if (words[ratio_word(relation) - 1] != kTypeRatio || !plausible_clock_ratio(words[ratio_word(relation)]))
        return "the clock ratio record is not the one this build understands";
    return {};
}

}  // namespace

bool plausible_clock_ratio(std::uint32_t ratio) { return ratio >= 0x4000 && ratio <= 0x40000; }  // 0.25 to 4

std::string ClkDom::find_xbar_ratio() {
    if (ratio_relation_) return {};
    if (telemetry_.arch() != kArchBlackwell) return "the XBAR ratio is known only on Blackwell";
    Nvapi& a = gpu_.nvapi;
    const auto get = a.ok ? a.get<HandlePtrFn>(kPropInfoGet) : nullptr;
    if (!get) return "the driver does not expose the clock ratio";
    if (ratio_attempts_ >= 3) return "the clock ratio table was not readable; Refresh capabilities retries it";
    ++ratio_attempts_;
    Words info(kInfoVersion / 4, 0);
    info[0] = kInfoVersion;
    if (const int status = get(a.gpu, info.data())) return "clock ratio table read failed (status " + std::to_string(status) + ")";
    if (info[0] != kInfoVersion) return "the clock ratio table did not echo its version";
    // The table can list several GPC to XBAR ratios. On an RTX 5090 the first one, 0.8999, is what the
    // measured clocks follow; the others (0.80, 1.2, 1.5, 2.0) are not in use.
    for (std::uint32_t r = 0; r < kRelations; ++r) {
        if (!selected(info, kInfoMask, r)) continue;
        const std::uint32_t* record = &info[(kInfoRecords + r * kInfoStride) / 4];
        const std::uint32_t source = record[1] & 0xFF, target = (record[1] >> 8) & 0xFF;
        if (record[0] != kTypeRatio || source != kGpc || target != kClkDomXbar) continue;
        // The driver lists the ratio and its inverse, which checks both field positions.
        const double product = (record[2] / 65536.0) * (record[3] / 65536.0);
        if (!plausible_clock_ratio(record[2]) || std::fabs(product - 1.0) > 0.005)
            return "the clock ratio table is not the one this build understands";
        ratio_relation_ = r;
        ratio_initial_ = record[2];
        return {};
    }
    return "the driver lists no ratio between the core and XBAR clocks";
}

std::pair<std::optional<XbarRatio>, std::string> ClkDom::read_xbar_ratio() {
    std::string error = find_xbar_ratio();
    if (!error.empty()) return {std::nullopt, error};
    Words words;
    error = read_control(gpu_.nvapi, *ratio_relation_, words);
    if (!error.empty()) return {std::nullopt, error};
    return {XbarRatio{*ratio_relation_, words[ratio_word(*ratio_relation_)], ratio_initial_}, ""};
}

Outcome ClkDom::set_xbar_ratio(std::uint32_t relation, std::uint32_t ratio) {
    if (std::string error = find_xbar_ratio(); !error.empty()) return {false, error};
    if (relation != *ratio_relation_) return {false, "the selected clock relation is not the XBAR ratio"};
    if (!plausible_clock_ratio(ratio)) return {false, "the XBAR ratio must be between 25 % and 400 %"};
    Nvapi& a = gpu_.nvapi;
    const auto set = a.get<HandlePtrFn>(kPropControlSet);
    if (!set) return {false, "the driver does not expose the clock ratio setter"};
    Words request, check, back;
    if (std::string error = read_control(a, relation, request); !error.empty()) return {false, error};
    const std::uint32_t word = ratio_word(relation), was = request[word];
    if (was == ratio) return {true, "XBAR ratio already " + percent(ratio) + "; no write needed"};
    if (std::string error = read_control(a, relation, check); !error.empty()) return {false, error};
    if (check != request) return {false, "the clock ratio block changed between reads; no write issued"};
    request[word] = ratio;
    if (const int status = set(a.gpu, request.data()))
        return {false, "XBAR ratio write failed (status " + std::to_string(status) + ")"};
    if (std::string error = read_control(a, relation, back); !error.empty())
        return {false, "XBAR ratio sent, but its readback failed: " + error};
    if (back[word] != ratio)
        return {false, "XBAR ratio readback differs: requested " + percent(ratio) + ", stored " + percent(back[word])};
    return {true, "XBAR ratio " + percent(was) + " -> " + percent(ratio) + " of the core clock"};
}

}  // namespace druta::backend
