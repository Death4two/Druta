// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_signing_host.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
using namespace druta::ui;
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"%d: %s\n",__LINE__,#x);std::abort();}}while(false)
int main() {
    std::atomic<int> probes{0}, enables{0}, disables{0}, reboots{0};
    TestSigningActions api;
    api.probe = [&] { ++probes; TestSigningStatus s; s.administrator = true; return s; };
    api.execute = [&](bool enable) {
        ++(enable ? enables : disables);
        if (!enable) throw std::runtime_error("refused here");
        TestSigningResult r; r.ok = true; r.message = "done"; r.status.secure_boot = false; return r;
    };
    api.reboot = [&] { return ++reboots == 1 ? std::string() : std::string("no reboot"); };
    TestSigningHost host(api);
    const auto settle = [&] { for (int i = 0; i < 2000 && host.pending(); ++i) { host.consume(nullptr); Sleep(1); } CHECK(!host.pending()); };
    // Nothing runs until something is asked for.
    host.consume(nullptr);
    CHECK(!host.pending() && !probes && !enables && !host.view().open);
    host.open(); CHECK(host.view().open);
    host.request(TestSigningViewIntent::refresh); CHECK(host.pending());
    host.consume(nullptr); CHECK(host.view().busy);
    settle();
    CHECK(probes == 1 && !host.view().busy && host.view().status && host.view().status->administrator == std::optional<bool>(true) && !host.view().result);
    // Two requests run one after the other, each with its own result.
    host.request(TestSigningViewIntent::enable); host.request(TestSigningViewIntent::reboot); settle();
    CHECK(enables == 1 && reboots == 1 && host.view().status->secure_boot == std::optional<bool>(false));
    CHECK(host.view().result && host.view().result->message.find("shutdown /a") != std::string::npos);
    host.request(TestSigningViewIntent::reboot); settle();
    CHECK(host.view().result->message == "no reboot" && !host.view().result->ok);
    host.request(TestSigningViewIntent::disable); settle();
    CHECK(disables == 1 && host.view().result->message == "refused here" && !host.view().busy);
    std::puts("Test signing host passed");
}
