// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "editor.h"

namespace druta::ui::overrides {

// The caller runs these on its backend thread and hands the result back on the rendering
// thread: refresh -> Editor::set_data(read_editor()), prepare -> set_prepared(prepare()),
// apply and restore -> launch_helper(), then close Druta. A failure goes to set_error().
// draw_editor() has already called Editor::begin() when it calls one of them.
struct HeldMaximum { double mhz = 0, mv = 0; bool steady = false; };
struct EditorActions {
    std::function<void()> refresh;
    std::function<void(Json edit)> prepare;
    std::function<void()> choose_bios;  // asks for a file and hands it to Editor::set_bios_file()
    std::function<void(Json receipt)> apply, restore;
    std::function<void()> lock_max;    // holds the highest V/F point, beside Boost Lock+
    std::optional<HeldMaximum> held_max;  // while it is held
    std::function<void(bool on)> set_steady;  // "Keep clock steady", for this hold and later ones
    bool keep_steady = false;
    bool administrator = false;  // of this process; Apply and Restore need it
    bool unlocked = false;       // "Unlock controls"
    bool busy = false;           // another operation of the application is running
    bool settled = true;         // the result of the last operation was used; until then nothing is read automatically
    bool quiet = false;          // during a refresh that the user did not ask for
    std::string last_recovery;   // the message of the last recovery result of this GPU, or empty
};

void draw_editor(Editor& editor, EditorActions& actions);
// The short table of limits.h with the same actions. Reads the fields by itself the first time it is
// drawn for a GPU. compact: for a wide and low panel, with the rows in blocks beside each other.
// boost_only: without the table, for a generation of which only Temp Boost is understood.
void draw_bios_limits(Editor& editor, EditorActions& actions, bool compact = false, bool boost_only = false);

// Asked after Reset controls while BIOS or driver setting changes are still active: whether to undo all of
// them too, which restarts the GPU. receipt is the active one; the answer makes it null. The question is
// only taken while ready.
void draw_reset_question(Json& receipt, bool ready, bool administrator, const std::function<void(Json receipt)>& restore_all);

}  // namespace druta::ui::overrides
