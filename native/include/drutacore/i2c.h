/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DRUTACORE_I2C_H
#define DRUTACORE_I2C_H
/* Included by drutacore.h after dc_error. */
#ifdef __cplusplus
extern "C" {
#endif
/* One NVAPI Ex transaction on the selected, freshly PCI-verified GPU.
 * port/reg are bytes, addr7 is a 7-bit bus address, width is 1..4 bytes.
 * Values use little-endian byte order; out is untouched on failure. No read or
 * write is retried. The transport refuses railctl's nonvolatile/password
 * commands. Identity and regulator-specific authorization are the caller's
 * responsibility; a successful bus reply is not proof of controller identity.
 * Writes can have occurred on DC_E_FAILED: never repeat automatically.
 * error is optional, otherwise caller sets error->size = sizeof(dc_error).
 * Ex packet geometry is presently qualified for 64-bit processes only. */
DC_API dc_status DC_CALL dc_i2c_read(dc_gpu* gpu, uint32_t port, uint32_t addr7, uint32_t reg,
                                     uint32_t width, uint32_t* value, dc_error* error);
DC_API dc_status DC_CALL dc_i2c_write(dc_gpu* gpu, uint32_t port, uint32_t addr7, uint32_t reg,
                                      uint32_t width, uint32_t value, dc_error* error);
/* Block read (1..32 bytes) and family-scoped volatile controller write.
 * Family values: NCT3933=1, NCP4206=2, uP9512R=3, iCX=4,
 * MP2888=5. Board layouts, checked per chip address: MP2988 beside an MP29816=6, EVGA Classified=7,
 * Galax HOF=8, CHL8318 / MSI Lightning=9, VT1165=10, EVGA K|NGP|N RTX 2080 Ti=11,
 * ASUS ROG=12. Identity and exact readback remain caller duties. */
DC_API dc_status DC_CALL dc_i2c_read_bytes(dc_gpu*, uint32_t port, uint32_t addr7, uint32_t reg,
                                            uint8_t* out, uint32_t count, dc_error* error);
DC_API dc_status DC_CALL dc_i2c_controller_write(dc_gpu*, uint32_t family, uint32_t port, uint32_t addr7,
                                                  uint32_t reg, const uint8_t* data, uint32_t count, dc_error* error);
/* Reads one CHL8318 register. That part (address 0x46 only) has no register address
 * in its read: command 0xD1 selects the index, which changes no setting, and the
 * following plain read returns the byte. Both happen under one GPU lock. */
DC_API dc_status DC_CALL dc_i2c_indexed_read(dc_gpu*, uint32_t port, uint32_t addr7, uint32_t index,
                                              uint8_t* out, dc_error* error);
/* One register on one page (0 or 1) of an MPS MP29816, under one GPU lock: checks the controller's device ID, selects
 * the page if another one is selected, transfers, and selects the previous page again. Without may_select nothing is
 * ever written: a register on the other page is DC_E_UNAVAILABLE. A write takes only the offset register 0x22 (2 bytes),
 * and DC_OK means that it read back exactly. */
DC_API dc_status DC_CALL dc_i2c_paged_read(dc_gpu*, uint32_t port, uint32_t addr7, uint32_t page, uint32_t reg,
                                            uint8_t* out, uint32_t count, uint32_t may_select, dc_error* error);
DC_API dc_status DC_CALL dc_i2c_paged_write(dc_gpu*, uint32_t port, uint32_t addr7, uint32_t page, uint32_t reg,
                                             const uint8_t* data, uint32_t count, dc_error* error);
#ifdef __cplusplus
}
#endif
#endif
