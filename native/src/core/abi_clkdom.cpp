// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The C ABI of the private clock-domain rows (drutacore/clkdom.h).
#include "drutacore/clkdom.h"

#include <cstdio>
#include <cstring>

#include "backend/clkdom_names.h"
#include "core/abi_internal.h"
#include "core/mutex.h"

namespace {

using druta::backend::AllClocksPriv;
using druta::backend::PrivDomainRow;

AllClocksPriv payload_from(const uint32_t* words) {
    AllClocksPriv pc{};
    std::memcpy(pc.w, words, sizeof(pc.w));
    return pc;
}

void put_rows(const std::vector<PrivDomainRow>& rows, dc_clock_domains* out) {
    const uint32_t size = out->size;
    std::memset(out, 0, sizeof(*out));
    out->size = size;
    // At most one row per domain, so the 32 slots always suffice.
    const std::size_t count = std::min<std::size_t>(rows.size(), DC_PRIV_DOMAINS);
    for (std::size_t k = 0; k < count; ++k) {
        const PrivDomainRow& r = rows[k];
        dc_clock_domain_row& c = out->rows[k];
        c.domain = r.domain;
        DC_COPY(c.name, r.name);
        DC_COPY(c.grade, r.grade);
        DC_COPY(c.kind, r.kind);
        c.prog_khz = r.prog_khz;
        c.meas_khz = r.meas_khz;
        c.flags = r.flags;
        c.srcid = r.srcid;
        c.scale = r.scale;
        c.has_prog_mhz = r.prog_mhz ? 1 : 0;
        c.has_meas_mhz = r.meas_mhz ? 1 : 0;
        c.has_delta_mhz = r.delta_mhz ? 1 : 0;
        c.prog_mhz = r.prog_mhz.value_or(0.0);
        c.meas_mhz = r.meas_mhz.value_or(0.0);
        c.delta_mhz = r.delta_mhz.value_or(0.0);
    }
    out->count = static_cast<uint32_t>(count);
}

}  // namespace

extern "C" {

DC_API dc_status DC_CALL dc_gpu_public_clock_readings(dc_gpu* handle, dc_public_clock_readings* out) {
    if (!handle || !out || out->size != sizeof(*out)) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        auto& nv = handle->gpu.nvml;
        using Read = int(DRUTA_CDECL*)(void*, unsigned, unsigned*);
        const auto read = nv.ok ? nv.get<Read>("nvmlDeviceGetClockInfo") : nullptr;
        dc_public_clock_readings result{};
        result.size = sizeof(result);
        if (read) {
            for (unsigned type : {0u, 2u, 3u}) {
                unsigned mhz = 0;
                if (read(nv.dev, type, &mhz) == 0 && mhz > 0 && mhz <= 40000) {
                    result.present |= 1u << type;
                    result.mhz[type] = mhz;
                }
            }
        }
        *out = result;
        return result.present ? DC_OK : DC_E_UNAVAILABLE;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_xbar_ratio_get(dc_gpu* handle, dc_xbar_ratio* out, dc_outcome* why) {
    if (!handle || !out || out->size != sizeof(*out) || !why) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        const auto [ratio, error] = handle->clkdom.read_xbar_ratio();
        druta::abi::put_outcome({ratio.has_value(), error}, why);
        if (!ratio) return DC_E_UNAVAILABLE;
        *out = {sizeof(*out), ratio->relation, ratio->ratio, ratio->initial};
        return DC_OK;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_xbar_ratio_set(dc_gpu* handle, uint32_t relation, uint32_t ratio, dc_outcome* out) {
    if (!handle || !out) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        druta::abi::put_outcome(handle->clkdom.set_xbar_ratio(relation, ratio), out);
        return DC_OK;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_direct_clocks(dc_gpu* handle, dc_direct_clock* out, size_t capacity, size_t* count,
                                              dc_outcome* why) {
    if (!handle || !out || !count || !why) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        const auto [rows, error] = handle->direct_clocks.read();
        druta::abi::put_outcome({error.empty(), error}, why);
        *count = rows.size();
        if (!error.empty()) return DC_E_UNAVAILABLE;
        if (rows.size() > capacity) return DC_E_BUFFER;
        for (size_t i = 0; i < rows.size(); ++i) {
            out[i] = {rows[i].slot, rows[i].scale, rows[i].khz, rows[i].original, rows[i].requested ? 1 : 0, {}};
            std::snprintf(out[i].name, sizeof out[i].name, "%s", rows[i].name);
        }
        return DC_OK;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_direct_clock_set(dc_gpu* handle, uint32_t slot, uint32_t khz, dc_outcome* out) {
    if (!handle || !out) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        druta::abi::put_outcome(khz ? handle->direct_clocks.set(slot, khz) : handle->direct_clocks.release(slot), out);
        return DC_OK;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_driver_voltages(dc_gpu* handle, dc_driver_voltage* out, size_t capacity, size_t* count,
                                                dc_outcome* why) {
    if (!handle || !out || !count || !why) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        const auto [rows, error] = handle->driver_voltages.read();
        druta::abi::put_outcome({error.empty(), error}, why);
        *count = rows.size();
        if (!error.empty()) return DC_E_UNAVAILABLE;
        if (rows.size() > capacity) return DC_E_BUFFER;
        for (size_t i = 0; i < rows.size(); ++i)
            out[i] = {rows[i].id, rows[i].voltage_uv, rows[i].offset_uv, rows[i].minimum_uv, rows[i].maximum_uv, rows[i].original_uv};
        return DC_OK;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_driver_voltage_set(dc_gpu* handle, uint32_t id, int32_t offset_uv, dc_outcome* out) {
    if (!handle || !out) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        druta::abi::put_outcome(handle->driver_voltages.set(id, offset_uv), out);
        return DC_OK;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_power_target(dc_gpu* handle, dc_power_target* out, dc_outcome* why) {
    if (!handle || !out || !why) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        const auto [target, error] = handle->power_target.read();
        druta::abi::put_outcome({error.empty(), error}, why);
        *out = {};
        if (!error.empty()) return DC_E_UNAVAILABLE;
        if (target) *out = {1, target->current, target->minimum, target->original, target->maximum};
        return DC_OK;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_power_target_set(dc_gpu* handle, uint32_t pcm, dc_outcome* out) {
    if (!handle || !out) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        druta::abi::put_outcome(handle->power_target.set(pcm), out);
        return DC_OK;
    } catch (...) { return DC_E_FAILED; }
}

DC_API dc_status DC_CALL dc_gpu_msvdd_domains_get(dc_gpu* handle, uint32_t which, uint32_t* out,
                                                  size_t capacity, size_t* count) {
    if (!handle || which > 1 || !count || (!out && capacity)) return DC_E_ARGUMENT;
    try {
        druta::LockGuard guard(handle->gpu.lock());
        const auto& domains = which == 0 ? handle->clkdom.msvdd_domains_written()
                                        : handle->clkdom.msvdd_domains_seen();
        *count = domains.size();
        if (domains.size() > capacity) return DC_E_BUFFER;
        if (!domains.empty()) std::copy(domains.begin(), domains.end(), out);
        return DC_OK;
    } catch (...) {
        return DC_E_FAILED;
    }
}

DC_API dc_status DC_CALL dc_gpu_clock_domains(dc_gpu* handle, const uint32_t* words, int32_t has_core,
                                              uint32_t core_mhz, int32_t has_mem, uint32_t mem_mhz,
                                              dc_clock_domains* out) {
    if (!handle || !out || out->size != sizeof(dc_clock_domains)) return DC_E_ARGUMENT;
    druta::LockGuard guard(handle->gpu.lock());
    std::optional<AllClocksPriv> pc;
    if (words)
        pc = payload_from(words);
    else
        pc = handle->telemetry.priv_clocks();
    if (!pc) return DC_E_UNAVAILABLE;  // Python's (None, PRIV_UNAVAIL)
    // Python asks clkdom_is_blackwell() and then arch(): two reads, because an
    // unrecognised or failed answer is not cached and is asked for again.
    const std::optional<uint32_t> first = handle->telemetry.arch();
    const bool blackwell = first && *first == 10;
    const std::optional<uint32_t> architecture = handle->telemetry.arch();
    put_rows(druta::backend::read_clock_domains(*pc, druta::abi::optional_u32(has_core, core_mhz),
                                                druta::abi::optional_u32(has_mem, mem_mhz), blackwell, architecture),
             out);
    return DC_OK;
}

DC_API dc_status DC_CALL dc_clock_domains_classify(const uint32_t* words, size_t word_count, int32_t has_core,
                                                   uint32_t core_mhz, int32_t has_mem, uint32_t mem_mhz,
                                                   int32_t has_arch, uint32_t architecture,
                                                   dc_clock_domains* out) {
    if (!words || word_count != DC_PRIV_CLK_WORDS || !out || out->size != sizeof(dc_clock_domains))
        return DC_E_ARGUMENT;
    const AllClocksPriv pc = payload_from(words);
    const std::optional<uint32_t> arch = druta::abi::optional_u32(has_arch, architecture);
    put_rows(druta::backend::read_clock_domains(pc, druta::abi::optional_u32(has_core, core_mhz),
                                                druta::abi::optional_u32(has_mem, mem_mhz), arch && *arch == 10, arch),
             out);
    return DC_OK;
}

}  // extern "C"
