// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend/legacy_p0.h"

#include <string>

#include "backend/nvapi.h"
#include "core/calling.h"
#include "core/mutex.h"
#include "core/sleep.h"

namespace druta::backend {
namespace {

using ForcePstateFn = int(DRUTA_CDECL*)(void*, std::uint32_t, std::uint32_t);

// NVAPI's not supported, no implementation, invalid argument and no privilege: refused in full, so
// there is nothing to release. Any other failure may follow an accepted request.
bool refused(int status) { return status == -104 || status == -3 || status == -5 || status == -137; }

}  // namespace

int LegacyP0::force(std::uint32_t pstate, std::uint32_t flags) {
    Nvapi& a = gpu_.nvapi;
    return a.get<ForcePstateFn>(nvapi_id::ForcePstate)(a.gpu, pstate, flags);
}

bool LegacyP0::supported() {
    Nvapi& a = gpu_.nvapi;
    if (!(a.ok && a.interface(nvapi_id::ForcePstate) && gpu_.pairing_error.empty())) return false;
    auto arch = telemetry_.arch();  // an absent architecture is not one of them
    return arch && DC_ARCH_BEFORE_PASCAL(*arch);
}

Outcome LegacyP0::hold() {
    bool already_owned;
    {
        LockGuard guard(gpu_.lock());
        if (!supported()) return {false, "legacy P0 hold is unavailable on this GPU/driver"};
        already_owned = owned();
        if (!already_owned) {
            // A transport failure can follow an accepted write. Own the request before calling
            // so a failed rollback remains retryable.
            owned_ = true;
            int status = force(0, 2);
            if (refused(status)) {
                owned_ = false;
                return {false, "P0 request refused (NVAPI status " + std::to_string(status) + ")"};
            }
            if (status != 0) {
                return {false, "P0 request failed (NVAPI status " + std::to_string(status) +
                               "); possible ownership retained for explicit release"};
            }
        }
    }
    const std::string reason = "P0 and its top memory band were not observed";
    int consecutive = 0;
    for (int sample = 0; sample < 20; ++sample) {
        Snapshot data = telemetry_.read();  // takes Gpu::lock() for the sample
        // The telemetry fields are uint32: present values are finite by construction, so Python's
        // math.isfinite checks on top and mem always hold here.
        bool good = data.pstate && *data.pstate == 0 && data.mem_p0max && *data.mem_p0max > 0 && data.mem &&
                    static_cast<double>(*data.mem) >= static_cast<double>(*data.mem_p0max) * 0.97;
        consecutive = good ? consecutive + 1 : 0;
        if (consecutive >= 3) {
            std::string core = data.core ? std::to_string(*data.core) : std::string("?");
            return {true, "P0 held; core " + core + " MHz, memory " + std::to_string(*data.mem) +
                              " MHz (not a maximum-core lock)"};
        }
        sleep_ms(100);  // without the lock: a telemetry tick may run meanwhile
    }
    if (already_owned) return {false, reason + "; existing session P0 hold retained"};
    LockGuard guard(gpu_.lock());
    Outcome released = release();
    return {false, reason + "; " + (released.ok ? released.message : "RELEASE FAILED: " + released.message)};
}

Outcome LegacyP0::release() {
    if (!owned()) return {true, "this session owns no legacy P0 hold"};
    int status = force(16, 2);
    if (status != 0) return {false, "P0 release failed (NVAPI status " + std::to_string(status) + ")"};
    // Automatic behaviour may still be P0 under load. Waiting for P8 would incorrectly report a
    // failed release while a game is running.
    owned_ = false;
    return {true, "P0 request released; automatic performance states restored"};
}

Outcome LegacyP0::request(bool& acquired) {
    acquired = false;
    // verification_legacy_p0's own refusal, repeated here so the entry never calls an absent export.
    auto arch = telemetry_.arch();
    if (!(arch && DC_ARCH_BEFORE_MAXWELL(*arch)) || !supported())
        return {false, "Legacy P0 request is unavailable; verification cannot write"};
    if (owned()) return {true, ""};
    // A transport failure may follow an accepted write.
    acquired = true;
    owned_ = true;
    int status = force(0, 2);
    if (refused(status)) owned_ = acquired = false;
    if (status != 0) return {false, "Legacy P0 request failed (NVAPI status " + std::to_string(status) + ")"};
    return {true, ""};
}

namespace {
constexpr std::uint32_t kAdaptive = 3, kOff = 6, kOn = 7;
using PowerMizerGetFn = int(DRUTA_CDECL*)(void*, std::uint32_t, std::uint32_t, std::uint32_t*);
using PowerMizerSetFn = int(DRUTA_CDECL*)(void*, std::uint32_t, std::uint32_t, std::uint32_t);
}  // namespace

AdaptiveClocking::State AdaptiveClocking::read(Values& values) {
    values = {};
    Nvapi& a = gpu_.nvapi;
    if (!(a.ok && a.interface(nvapi_id::PowerMizerInfoGet) && a.interface(nvapi_id::PowerMizerInfoSet) &&
          gpu_.pairing_error.empty()))
        return State::unavailable;
    auto arch = telemetry_.arch();
    if (!arch) return State::unreadable;
    if (!DC_ARCH_BEFORE_PASCAL(*arch) && *arch != DC_ARCH_PASCAL) return State::unavailable;
    bool any = false, on = false;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        std::uint32_t value = 0;
        const int status = a.get<PowerMizerGetFn>(nvapi_id::PowerMizerInfoGet)(a.gpu, sources[i], kAdaptive, &value);
        if (refused(status)) continue;
        if (status != 0 || (value != kOff && value != kOn)) return State::unreadable;
        values[i] = value;
        any = true;
        on = on || value == kOn;
    }
    return !any ? State::unavailable : on ? State::on : State::off;
}

AdaptiveClocking::State AdaptiveClocking::read() {
    Values values;
    return read(values);
}

Outcome AdaptiveClocking::write(const Values& wanted) {
    Nvapi& a = gpu_.nvapi;
    int failed = 0;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (!wanted[i]) continue;
        const int status = a.get<PowerMizerSetFn>(nvapi_id::PowerMizerInfoSet)(a.gpu, sources[i], kAdaptive, wanted[i]);
        if (status != 0 && !failed) failed = status;
    }
    if (failed) return {false, "adaptive clocking request failed (NVAPI status " + std::to_string(failed) + ")"};
    Values after;
    const State state = read(after);
    if (state == State::unavailable || state == State::unreadable) return {false, "adaptive clocking could not be read back"};
    if (after != wanted) return {false, "the driver did not keep the adaptive clocking request"};
    return {true, state == State::on ? "adaptive clocking is on" : "adaptive clocking is off"};
}

Outcome AdaptiveClocking::set(bool on) {
    Values before;
    const State state = read(before);
    if (state == State::unavailable) return {false, "adaptive clocking is unavailable on this GPU/driver"};
    if (state == State::unreadable) return {false, "adaptive clocking could not be read; nothing was written"};
    Values wanted = before;
    for (auto& value : wanted)
        if (value) value = on ? kOn : kOff;
    if (!original_) original_ = before;
    Outcome out = write(wanted);
    if (!out.ok) {
        const Outcome back = write(before);
        out.message += back.ok ? "; the earlier setting is back" : "; the earlier setting could not be put back";
        if (back.ok && *original_ == before) original_.reset();
    } else if (*original_ == wanted) {
        original_.reset();
    }
    return out;
}

Outcome AdaptiveClocking::restore() {
    if (!original_) return {true, "adaptive clocking was not changed"};
    Outcome out = write(*original_);
    if (out.ok) original_.reset();
    return out;
}

}  // namespace druta::backend
