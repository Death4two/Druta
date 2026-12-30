// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_signing_host.h"
#include <chrono>
#include <future>
#include <optional>
#include <utility>
#include <vector>
namespace druta::ui {
namespace {
struct Outcome {
    std::optional<TestSigningStatus> status;
    std::optional<TestSigningResult> result;
};
std::string schedule_reboot() {
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH) return "System directory unavailable";
    const std::wstring exe = std::wstring(system, length) + L"\\shutdown.exe";
    std::wstring line = L"\"" + exe + L"\" /r /t 10 /c \"Druta: applying test signing (shutdown /a aborts)\"";
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        return "Could not schedule reboot";
    CloseHandle(process.hThread);
    std::string error;
    DWORD code = 1;
    if (WaitForSingleObject(process.hProcess, 20000) != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
        error = "Reboot scheduling timed out or exit was not confirmed";
    } else if (!GetExitCodeProcess(process.hProcess, &code) || code) error = "Reboot scheduling failed";
    CloseHandle(process.hProcess);
    return error;
}
Outcome run(TestSigningViewIntent intent, const TestSigningActions& api) {
    Outcome out;
    const auto say = [&](std::string text) { TestSigningResult result; result.message = std::move(text); out.result = std::move(result); };
    try {
        switch (intent) {
        case TestSigningViewIntent::refresh:
            out.status = api.probe ? api.probe() : read_test_signing_status();
            break;
        case TestSigningViewIntent::enable:
        case TestSigningViewIntent::disable: {
            const bool enable = intent == TestSigningViewIntent::enable;
            out.result = api.execute ? api.execute(enable) : execute_test_signing(enable);
            out.status = out.result->status;
            break;
        }
        case TestSigningViewIntent::reboot: {
            const auto error = api.reboot ? api.reboot() : schedule_reboot();
            say(error.empty() ? "Reboot requested in 10 seconds; run shutdown /a to abort." : error);
            break;
        }
        }
    } catch (const std::exception& error) { say(error.what()); }
    return out;
}
}
struct TestSigningHost::Impl {
    TestSigningActions api;
    TestSigningViewState view;
    std::vector<TestSigningViewIntent> intents;
    std::future<Outcome> job;
};
TestSigningHost::TestSigningHost(TestSigningActions api) : impl_(std::make_unique<Impl>()) { impl_->api = std::move(api); }
TestSigningHost::~TestSigningHost() = default;
void TestSigningHost::open() { impl_->view.open = true; }
void TestSigningHost::request(TestSigningViewIntent intent) { impl_->intents.push_back(intent); }
bool TestSigningHost::pending() const { return impl_->job.valid() || !impl_->intents.empty(); }
const TestSigningViewState& TestSigningHost::view() const { return impl_->view; }
void TestSigningHost::draw() {
    const auto next = draw_test_signing(impl_->view);
    impl_->intents.insert(impl_->intents.end(), next.begin(), next.end());
}
void TestSigningHost::consume(HWND window) {
    auto& p = *impl_;
    if (p.job.valid() && p.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto done = p.job.get();
        p.view.busy = false;
        if (done.status) p.view.status = std::move(done.status);
        if (done.result) p.view.result = std::move(done.result);
    }
    if (p.job.valid() || p.intents.empty()) return;
    const auto intent = p.intents.front();
    p.intents.erase(p.intents.begin());
    p.view.busy = true;
    p.job = std::async(std::launch::async, [intent, window, api = p.api] {
        auto out = run(intent, api);
        if (window) PostMessageW(window, WM_NULL, 0, 0);
        return out;
    });
}
}
