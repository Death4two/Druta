/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Access to the registers of a card through InpOut's kernel driver (inpoutx64.sys, Copyright (c) 2003-2015
 * Phil Gibbons, portions Copyright (c) 2000 logix4u.net, MIT). Druta talks to the driver itself and carries
 * the signed file, so InpOut's DLL is not needed.
 *
 * The driver maps any physical memory for any program while it runs. Druta therefore starts it only while
 * the user's Direct access switch is on, maps one page of the card's registers and one of its memory, and removes a driver that it
 * installed when the port closes. */
#pragma once
#include "radeon_smu.h"
#include <memory>
#include <string>

namespace druta::ui {
// The driver is used as it is if one runs already. Needs administrator rights otherwise.
// memory: may be empty, then the port has registers only.
std::unique_ptr<RegisterPort> open_inpout(RegisterBlock block, RegisterBlock memory, std::string& error);
std::string inpout_start_error(uint32_t code);
}
