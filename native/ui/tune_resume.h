// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The user's clocks and limits across a GPU restart that Druta makes for a BIOS or driver setting change.
// The driver forgets them then. They are captured before, and set once in the window that opens after it.
#pragma once
#include <optional>
#include <string>
#include <vector>
#include "profile_io.h"
namespace druta::ui {
struct SessionSnapshot;
struct TuneResume {
    std::string uuid, slot;
    ProfileJson document;             // a full tune with only what differs from the card's own settings; or null
    std::optional<double> xbar_ratio; // not part of a profile
    bool empty() const { return document.is_null() && !xbar_ratio; }
};
// What the restart must not bring back besides: the change itself sets new power limits or voltage requests.
struct TuneKeep { bool power = true, voltage = true; };
TuneResume tune_for_restart(ProfileJson full_tune, const SessionSnapshot& before, TuneKeep keep = {});
// Takes out what this card does not accept any more, for example an offset past the range that the change
// has lowered, and names it. A single value out of range would otherwise stop all the others.
std::vector<std::string> fit_tune(TuneResume&, const SessionSnapshot& now);

void write_tune_resume(const std::wstring& path, const TuneResume&);
// Removes the file first: a setting that stops the GPU is not set a second time. None when there is no usable file.
std::optional<TuneResume> take_tune_resume(const std::wstring& path);
}
