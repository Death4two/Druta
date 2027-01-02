// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Boost Lock+: keeps the V/F curves of the core, crossbar and SYS clocks from following the GPU
// temperature. The BIOS side is in bios_fields_core_curve.cpp; the contract compares the limits and
// the equations the driver loaded.
//
// RTX 20 BIOSes get only Temp Boost: bios_fields_core_curve_v35.cpp works the temperature out of the equations
// of the core clock and leaves every limit alone.
//
// Contract: {"slot", "before", "after"}: the limits by variable, and "equations": {"before", "after"},
// their digests, when equations change: they read another temperature, or none.
#pragma once

#include "common.h"

namespace druta::ui::overrides {

inline constexpr const char* kBoostLock = "core_curve.boost_lock";
// Of its field: only Temp Boost is offered for this BIOS, not the hold of Boost Lock+.
inline constexpr const char* kBoostOnly = "temperature_only";
inline constexpr const char* kBoostOnlyText =
    "Keeps the core, crossbar and SYS clocks from dropping when the GPU gets warm: they are always calculated for the "
    "temperature at which a cool GPU gets its full clocks, taken from this card's BIOS.\nIt does not hold a clock or a "
    "voltage, and the GPU still lowers its clocks when idle. It may be less stable when hot. Not tested on a card.\n"
    "Restarts the GPU and stays on until you turn it off, use Reset controls or restart Windows.";

extern const Family core_curve_family;

// The contract from a capture of read_model_inputs(), or {} when the change is not selected.
// equations is a read_equations(), needed when core_curve_changes_equations().
Json core_curve_contract(const Json& capture, const Json& equations, const Json& inspection, const Json& changes);
bool core_curve_changes_equations(const Json& inspection);
// The contract of the change put on top of another one in the same restart. inspection is of the image that one
// gives. loaded is the contract of the same change when it runs already, or null. The digests cover every
// equation, so they are left out when the other change edits some: then the verified image alone stands for them.
Json core_curve_contract_above(dc_gpu* gpu, const Json& inspection, const Json& loaded, bool equations_kept);

// Whether the core clock is fixed after this receipt. The first version only capped the temperature, the
// second left the crossbar and SYS clocks out: the BIOS field is then still offered.
bool fixes_core_curve(const Json& receipt);

}  // namespace druta::ui::overrides
