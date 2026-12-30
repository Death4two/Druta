/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <filesystem>
namespace druta::ui {
struct ViewState;
struct I2cField;
// Where the NCT3933U display choice is remembered. Unset: for this connection only.
void set_nct3933_display_file(std::filesystem::path);
// The value this controller can really take, nearest to the one chosen.
void snap_i2c_value(double& value,const I2cField& field);
void draw_i2c_gate(ViewState& state);
// compact: for a panel over the whole width, behind its heading. Without the typed route, which
// draw_i2c_routing() has.
void draw_i2c_panel(ViewState& state, bool compact = false);
void draw_i2c_routing(ViewState& state);
// With Auto connect on: one read-only search per opened GPU, on any page.
void request_i2c_auto_connect(ViewState& state);
}
