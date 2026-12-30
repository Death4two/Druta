// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <memory>
#include <string>
#include "test_signing_view.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
namespace druta::ui {
// Empty members use Windows itself.
struct TestSigningActions {
    std::function<TestSigningStatus()> probe;
    std::function<TestSigningResult(bool enable)> execute;
    std::function<std::string()> reboot; // an error, or empty
};
// Runs the actions of the test signing window beside the UI thread, one at a time.
class TestSigningHost {
public:
    explicit TestSigningHost(TestSigningActions api = {});
    ~TestSigningHost();
    TestSigningHost(const TestSigningHost&) = delete;
    TestSigningHost& operator=(const TestSigningHost&) = delete;
    void open();
    void request(TestSigningViewIntent intent);
    void draw();
    // Takes a finished action and starts the next; the window is woken when one finishes.
    void consume(HWND window);
    bool pending() const;
    const TestSigningViewState& view() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
