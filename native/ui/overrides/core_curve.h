// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Boost Lock+: keeps the V/F curves of the core, crossbar and SYS clocks from following the GPU
// temperature. The BIOS side is in bios_fields_core_curve.cpp; the contract compares the limits and
// the equations the driver loaded.
//
// Contract: {"slot", "before", "after"}: the limits by variable, and "equations": {"before", "after"},
// their digests, when equations have to read another temperature.
#pragma once

#include "common.h"

namespace druta::ui::overrides {

inline constexpr const char* kBoostLock = "core_curve.boost_lock";

extern const Family core_curve_family;

// The contract from a capture of read_model_inputs(), or {} when the change is not selected.
// equations is a read_equations(), needed when core_curve_moves_inputs().
Json core_curve_contract(const Json& capture, const Json& equations, const Json& inspection, const Json& changes);
bool core_curve_moves_inputs(const Json& inspection);
// The contract of the change put on top of another one in the same restart. inspection is of the image that one
// gives. loaded is the contract of the same change when it runs already, or null. The digests cover every
// equation, so they are left out when the other change edits some: then the verified image alone stands for them.
Json core_curve_contract_above(dc_gpu* gpu, const Json& inspection, const Json& loaded, bool equations_kept);

// Whether the core clock is fixed after this receipt. The first version only capped the temperature, the
// second left the crossbar and SYS clocks out: the BIOS field is then still offered.
bool fixes_core_curve(const Json& receipt);

}  // namespace druta::ui::overrides
