// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The short table of BIOS limits: the few fields most users change, in the terms they know them by.
// It holds no drafts of its own. Every input writes to the Editor's fields, so the full list, the
// preview and the undo see the same edit.
#pragma once

#include <optional>

#include "editor.h"

namespace druta::ui::overrides {

// One input. It shows sign * field + shift: ALT is stored as an addend to REL but known as a voltage,
// and a regulator offset is the distance of its base from the original one.
struct LimitCell {
    std::vector<EditorField*> fields;  // all take the typed value; the first one is shown
    double sign = 1, shift = 0;
    std::optional<double> active;  // what the driver uses, where the stored value says something else

    EditorField& field() const { return *fields.front(); }
    bool converted() const { return sign != 1 || shift != 0; }
};
struct LimitRow {
    const char *group, *label, *hint;
    std::vector<LimitCell> cells;  // one, two (minimum and maximum, or default and maximum) or none
    std::string original, active, maximum;
    std::optional<double> ceiling;  // a higher value is not refused, but has no effect
    std::string unit;
    const char* reason = nullptr;  // why a row without cells cannot be changed
};

// The rows this GPU has, in the order they are shown. They point into editor and hold until its next read.
std::vector<LimitRow> limit_rows(Editor& editor);

std::string shown_text(const LimitCell& cell);  // of the draft, or the active value without one
void type_limit(Editor& editor, const LimitCell& cell, const std::string& text);
void reset_limit(Editor& editor, const LimitCell& cell);
bool limit_ceiling_exceeded(const LimitRow& row, const std::string& shown);
bool limit_changed(const LimitCell& cell);
std::string limit_problem(const LimitCell& cell);  // in the terms of the row
// Which of the changed values need a GPU restart of their own, as a sentence; empty when they fit together.
const char* separate_edits(Editor& editor);
// After the first of two values was typed: a default above its maximum takes the maximum along.
void raise_maximum(Editor& editor, const LimitRow& row);

}  // namespace druta::ui::overrides
