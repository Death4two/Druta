/* Druta - a monitor and tuner for NVIDIA GPUs.
 * Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The private clock getter's per-domain rows with their earned names
 * (nvbackend.GPU.read_clock_domains and nvbackend.classify_domain_names).
 * Included by drutacore.h.
 */
#ifndef DRUTACORE_CLKDOM_H
#define DRUTACORE_CLKDOM_H

#include "drutacore/drutacore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DC_PRIV_DOMAINS 32
#define DC_PRIV_CLK_WORDS 288

/* NVML current clock readings from this adapter. Bits 0, 2, 3 select
 * graphics, memory, video respectively. No private-array fallback. */
typedef struct dc_public_clock_readings {
    uint32_t size, present;
    uint32_t mhz[4];
} dc_public_clock_readings;
DC_API dc_status DC_CALL dc_gpu_public_clock_readings(dc_gpu* gpu, dc_public_clock_readings* out);

/* Blackwell: the ratio of the XBAR clock to the core clock, as unsigned 16.16 (65536 is 100 %).
 * initial is what the driver listed when this session first read it. DC_E_UNAVAILABLE leaves the
 * reason in why. The setter changes that one relation and checks the exact readback. */
typedef struct dc_xbar_ratio {
    uint32_t size;
    uint32_t relation;
    uint32_t ratio;
    uint32_t initial;
} dc_xbar_ratio;
DC_API dc_status DC_CALL dc_gpu_xbar_ratio_get(dc_gpu* gpu, dc_xbar_ratio* out, dc_outcome* why);
DC_API dc_status DC_CALL dc_gpu_xbar_ratio_set(dc_gpu* gpu, uint32_t relation, uint32_t ratio, dc_outcome* out);

/* Maxwell and older: one clock set to a frequency. All kHz are at `scale` (2: twice the frequency).
 * original is the value before this session's request; requested is 1 while that request is still
 * what the driver has programmed. A performance-state or boost change ends it.
 * dc_gpu_direct_clocks: DC_E_UNAVAILABLE leaves the reason in why. */
#define DC_DIRECT_CLOCKS_MAX 16
typedef struct dc_direct_clock {
    uint32_t slot;
    uint32_t scale;
    uint32_t khz;
    uint32_t original;
    int32_t requested;
    char name[12];
} dc_direct_clock;
DC_API dc_status DC_CALL dc_gpu_direct_clocks(dc_gpu* gpu, dc_direct_clock* out, size_t capacity, size_t* count,
                                              dc_outcome* why);
/* khz 0 returns the clock to its original value. */
DC_API dc_status DC_CALL dc_gpu_direct_clock_set(dc_gpu* gpu, uint32_t slot, uint32_t khz, dc_outcome* out);

/* Core voltage offsets of the public P-state table, in microvolts: one per P-state (id 0 to 15) and the
 * overvoltage entry of the whole card (id 16). Only entries the driver marks editable are listed.
 * original_uv is what a reset sends: 0, or the present offset where the range excludes 0.
 * dc_gpu_driver_voltages: DC_E_UNAVAILABLE leaves the reason in why. */
#define DC_DRIVER_VOLTAGES_MAX 17
#define DC_DRIVER_OVERVOLTAGE 16u
typedef struct dc_driver_voltage {
    uint32_t id;
    uint32_t voltage_uv;
    int32_t offset_uv, minimum_uv, maximum_uv, original_uv;
} dc_driver_voltage;
DC_API dc_status DC_CALL dc_gpu_driver_voltages(dc_gpu* gpu, dc_driver_voltage* out, size_t capacity, size_t* count,
                                                dc_outcome* why);
DC_API dc_status DC_CALL dc_gpu_driver_voltage_set(dc_gpu* gpu, uint32_t id, int32_t offset_uv, dc_outcome* out);

/* The board power limit in thousandths of a percent (NVAPI client power policies). present == 0: the
 * driver answered and lists no adjustable limit. dc_gpu_power_target: DC_E_UNAVAILABLE leaves the
 * reason in why. */
typedef struct dc_power_target {
    int32_t present;
    uint32_t current, minimum, original, maximum;
} dc_power_target;
DC_API dc_status DC_CALL dc_gpu_power_target(dc_gpu* gpu, dc_power_target* out, dc_outcome* why);
DC_API dc_status DC_CALL dc_gpu_power_target_set(dc_gpu* gpu, uint32_t pcm, dc_outcome* out);

/* One row of read_clock_domains. has_* == 0 is Python's None. */
typedef struct dc_clock_domain_row {
    uint32_t domain;
    char name[24];      /* "" when no name has been earned */
    char grade[16];     /* "confirmed" | "likely" | "unnamed" | "unpopulated" */
    char kind[12];      /* "freq" | "pcie_gen" */
    uint32_t prog_khz;
    uint32_t meas_khz;
    uint32_t flags;
    uint32_t srcid;
    uint32_t scale;
    int32_t has_prog_mhz;
    int32_t has_meas_mhz;
    int32_t has_delta_mhz;
    double prog_mhz;
    double meas_mhz;
    double delta_mhz;
} dc_clock_domain_row;

typedef struct dc_clock_domains {
    uint32_t size;      /* sizeof(dc_clock_domains), set by the caller */
    uint32_t count;
    dc_clock_domain_row rows[DC_PRIV_DOMAINS];
} dc_clock_domains;

/* read_clock_domains(pc, core_mhz, mem_nvml): `words` is a payload the caller already holds
 * (DC_PRIV_CLK_WORDS words, e.g. dc_telemetry.priv_clocks) or NULL to read the private getter now.
 * core/mem are the PUBLIC readings in MHz (has_* == 0: None). DC_E_UNAVAILABLE when the getter did
 * not answer (Python's (None, PRIV_UNAVAIL)); the architecture and the Blackwell flag come from the
 * handle, as GPU.arch() / clkdom_is_blackwell(). */
DC_API dc_status DC_CALL dc_gpu_clock_domains(dc_gpu* gpu, const uint32_t* words, int32_t has_core,
                                              uint32_t core_mhz, int32_t has_mem, uint32_t mem_mhz,
                                              dc_clock_domains* out);

/* The pure classifier over a caller-supplied payload: read_clock_domains' row loop followed by
 * classify_domain_names(rows, core_mhz, mem_nvml, blackwell=(architecture == 10), architecture).
 * has_arch == 0 is an unknown architecture (Python None). */
DC_API dc_status DC_CALL dc_clock_domains_classify(const uint32_t* words, size_t word_count, int32_t has_core,
                                                   uint32_t core_mhz, int32_t has_mem, uint32_t mem_mhz,
                                                   int32_t has_arch, uint32_t architecture,
                                                   dc_clock_domains* out);

#ifdef __cplusplus
}
#endif
#endif /* DRUTACORE_CLKDOM_H */
