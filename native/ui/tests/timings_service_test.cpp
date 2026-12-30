/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "timings_service.h"
#include "timing_fixture.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
using namespace druta::ui;
static unsigned checks = 0;
#define CHECK(x) do{++checks;if(!(x)){std::fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x);std::abort();}}while(false)
namespace {
dc_gpu_identity self{};
TimingFixture card;
uint32_t memory = 3500, pstate = 0;
int32_t offset = 0;
uint64_t present = 0;
int failed_reads = 0;
unsigned clock_count = 2;
bool foreign = false, locked_out = false;
dc_status DC_CALL identity(const dc_gpu*, dc_gpu_identity* out) { *out = self; if (foreign) ++out->nvapi_devid; return DC_OK; }
dc_status DC_CALL lock(dc_gpu*) { return locked_out ? DC_E_FAILED : DC_OK; }
dc_status DC_CALL unlock(dc_gpu*) { return DC_OK; }
dc_status DC_CALL telemetry(dc_gpu*, dc_telemetry* out) {
    if (failed_reads > 0) { --failed_reads; return DC_E_FAILED; }
    out->present = present; out->mem = memory; out->pstate = pstate; out->mem_off = offset;
    return DC_OK;
}
dc_status DC_CALL capabilities(dc_gpu*, dc_capabilities* out) {
    out->mem_clock_count = clock_count; out->mem_clocks[0] = 324; out->mem_clocks[1] = 3500;
    return DC_OK;
}
void reset() {
    card = {}; card.boot0 = 0x0F1000A1; // GK110B, as in a GeForce GTX 780 Ti
    card.words = {{"CONFIG0", 0x18647247}, {"CONFIG1", 0x01264290}, {"CONFIG3", 0x230041EF}};
    memory = 3500; pstate = 0; offset = 0; present = DC_T_MEM | DC_T_PSTATE | DC_T_MEM_OFF;
    failed_reads = 0; clock_count = 2; foreign = locked_out = false;
}
struct Bench {
    std::unique_ptr<TimingDevice> device = card.device();
    TimingsService service;
    Bench() : service(api(), reinterpret_cast<dc_gpu*>(1), self, *device) {}
    static TimingsApi api() { TimingsApi a; a.identity = identity; a.telemetry = telemetry; a.capabilities = capabilities; a.lock = lock; a.unlock = unlock; return a; }
    TimingBatchResult apply(const std::vector<TimingRequest>& r, const std::function<void(const TimingBatchPlan&)>& before = {}) { return service.apply(service.preview(r), before); }
    std::optional<uint32_t> value(const char* field) { return timing_value(service.capture(), field); }
};
void reading() {
    reset(); Bench b;
    const auto s = b.service.capture();
    CHECK(s.ok && s.top_band && s.writable && s.memory_clock_stable && s.codename == "GK110B" && s.slot == self.slot);
    // The values of the screenshot this page follows.
    CHECK(timing_value(s, "RC") == 71u && timing_value(s, "RFC") == 114u && timing_value(s, "RAS") == 50u && timing_value(s, "RP") == 24u);
    CHECK(timing_value(s, "CL") == 16u && !timing_value(s, "WR") && !timing_field(s, "WR")); // CONFIG2 did not answer
    CHECK(b.service.initial_snapshot());
    // A chip of a known generation without its own name.
    card.boot0 = 0x0F5000A1; CHECK(b.service.capture().ok && b.service.capture().codename == "Kepler");
    reset(); foreign = true; CHECK(!b.service.capture().ok);
    reset(); locked_out = true; CHECK(!b.service.capture().ok && card.reads == 0);
    reset(); card.read_error = "asleep"; CHECK(b.service.capture().message == "asleep");
}
void performance_state() {
    // Only P0 with a steady clock counts, or P2 at the highest memory clock the card lists.
    reset(); { Bench b; pstate = 8; memory = 324; CHECK(b.service.capture().ok && !b.service.capture().top_band && !b.service.initial_snapshot());
        const auto r = b.apply({{"RC", 70}}); CHECK(!r.ok && !r.may_have_changed && r.message.find("not at P0") != std::string::npos && card.writes.empty()); }
    reset(); { Bench b; pstate = 2; CHECK(b.service.capture().top_band); memory = 3000; CHECK(!b.service.capture().top_band); }
    reset(); { Bench b; pstate = 2; memory = 3600; offset = 200; CHECK(b.service.capture().top_band); clock_count = 0; CHECK(!b.service.capture().top_band); }
    reset(); { Bench b; pstate = 5; CHECK(!b.service.capture().top_band); }
    // A clock that moves during the read, a rounding step, and one failed read.
    reset(); { Bench b; card.before_read = [] { memory = 324; }; CHECK(!b.service.capture().top_band);
        memory = 3500; card.before_read = [] { memory = 3503; }; CHECK(b.service.capture().top_band); }
    reset(); { Bench b; failed_reads = 1; CHECK(b.service.capture().top_band); failed_reads = 4; const auto s = b.service.capture(); CHECK(s.ok && !s.top_band); }
    // Cards before Pascal may report no memory offset at all.
    reset(); { Bench b; present = DC_T_MEM | DC_T_PSTATE; CHECK(b.service.capture().top_band); const auto r = b.apply({{"RC", 70}}); CHECK(r.ok && b.value("RC") == 70u); }
    reset(); { Bench b; present = DC_T_MEM; const auto r = b.apply({{"RC", 70}}); CHECK(!r.ok && r.message.find("performance state") != std::string::npos && card.writes.empty()); }
}
void writing() {
    // One write per register with all its fields; every other bit stays.
    reset(); { Bench b; const auto r = b.apply({{"RC", 70}, {"FAW", 28}, {"RP", 23}});
        CHECK(r.ok && r.may_have_changed && card.writes.size() == 2 && card.writes[0].first == "CONFIG0" && card.writes[1].first == "CONFIG3");
        CHECK(b.value("RC") == 70u && b.value("RP") == 23u && b.value("FAW") == 28u && b.value("RAS") == 50u && b.value("PDEX") == 15u);
        CHECK((card.word("CONFIG0") & 0x80FFFF00u) == (0x18647247u & 0x80FFFF00u));
        CHECK(r.undo && r.undo->fields.size() == 3);
        const auto back = b.service.restore(*r.undo); CHECK(back.ok && card.word("CONFIG0") == 0x18647247 && card.word("CONFIG3") == 0x230041EF); }
    // Refused before any write.
    reset(); { Bench b; CHECK(!b.apply({{"RC", 256}}).ok && !b.apply({{"NOPE", 1}}).ok && !b.apply({}).ok && !b.apply({{"RC", 1}, {"RC", 2}}).ok && card.writes.empty()); }
    // Nothing to change writes nothing.
    reset(); { Bench b; const auto r = b.apply({{"RC", 71}}); CHECK(r.ok && !r.may_have_changed && !r.undo && card.writes.empty()); }
    // Volta and newer are only shown.
    reset(); { card.boot0 = 0x162000A1; Bench b; const auto r = b.apply({{"RC", 70}}); CHECK(!r.ok && !r.may_have_changed && card.writes.empty() && b.value("RC") == 71u); }
    // The card ignores the write, or keeps another value for one of the fields.
    reset(); { Bench b; card.ignore_writes = true; const auto r = b.apply({{"RC", 70}}); CHECK(!r.ok && r.may_have_changed && r.undo && r.message.find("ignored") != std::string::npos); }
    reset(); { Bench b; card.after_write = [] { card.set("CONFIG0", (card.word("CONFIG0") & ~0xFFu) | 90u); };
        const auto r = b.apply({{"RC", 70}, {"RP", 23}}); CHECK(!r.ok && r.message.find("RC") != std::string::npos && r.message.find("RP") == std::string::npos); }
    // The driver refuses, or its answer is lost.
    reset(); { Bench b; card.write_error = "refused"; card.sent_with_error = false; const auto r = b.apply({{"RC", 70}}); CHECK(!r.ok && !r.may_have_changed && !r.undo);
        card.sent_with_error = true; const auto lost = b.apply({{"RC", 70}}); CHECK(!lost.ok && lost.may_have_changed && lost.undo); }
    // The card leaves P0 after the first register: the second is not written, and Undo knows the first.
    reset(); { Bench b; card.after_write = [] { pstate = 8; memory = 324; };
        const auto r = b.apply({{"RC", 70}, {"FAW", 28}}); CHECK(!r.ok && r.may_have_changed && card.writes.size() == 1 && r.undo->fields.size() == 1);
        pstate = 0; memory = 3500; card.after_write = {}; CHECK(b.service.restore(*r.undo).ok && card.word("CONFIG0") == 0x18647247); }
    // The clock drops while the backup is being saved: nothing is written.
    reset(); { Bench b; unsigned saved = 0; const auto r = b.apply({{"RC", 70}}, [&](const TimingBatchPlan& undo) { ++saved; CHECK(undo.fields.size() == 1); pstate = 8; });
        CHECK(!r.ok && !r.may_have_changed && !r.undo && saved == 1 && card.writes.empty()); }
    // A failing backup stops the write.
    reset(); { Bench b; const auto r = b.apply({{"RC", 70}}, [](const TimingBatchPlan&) { throw std::runtime_error("disk full"); });
        CHECK(!r.ok && !r.may_have_changed && r.message.find("disk full") != std::string::npos && card.writes.empty()); }
    // A plan that another program's write, or a clock change, made old.
    reset(); { Bench b; const auto plan = b.service.preview({{"RC", 70}}); card.set("CONFIG0", 0x18647248); CHECK(!b.service.apply(plan).ok);
        card.set("CONFIG0", 0x18647247); memory = 3300; CHECK(!b.service.apply(plan).ok); memory = 3500; foreign = true; CHECK(!b.service.apply(plan).ok);
        foreign = false; CHECK(card.writes.empty() && b.service.apply(plan).ok); }
}
void going_back() {
    reset(); Bench b;
    CHECK(!b.service.restore_initial().ok); // never seen at P0
    (void)b.service.capture();
    std::optional<TimingBatchPlan> record;
    auto r = b.apply({{"RC", 70}}); merge_timing_undo(record, *r.undo);
    r = b.apply({{"RC", 65}, {"FAW", 28}}); merge_timing_undo(record, *r.undo);
    CHECK(record->fields.size() == 2);
    // A value this session never wrote is somebody else's.
    card.set("CONFIG0", (0x18647247u & ~0xFFu) | 99u); const auto writes = card.writes.size();
    CHECK(!b.service.restore(*record).ok && card.writes.size() == writes);
    // One it wrote earlier is its own.
    card.set("CONFIG0", (0x18647247u & ~0xFFu) | 70u); CHECK(b.service.restore(*record).ok);
    CHECK(card.word("CONFIG0") == 0x18647247 && card.word("CONFIG3") == 0x230041EF);
    // First values, also over foreign changes; another chip refuses.
    CHECK(b.apply({{"CL", 18}, {"RC", 60}}).ok); CHECK(b.service.restore_initial().ok);
    CHECK(card.word("CONFIG0") == 0x18647247 && card.word("CONFIG1") == 0x01264290);
    const auto again = b.service.restore_initial(); CHECK(again.ok && !again.may_have_changed);
    card.boot0 = 0x124000A1; CHECK(!b.service.restore_initial().ok);
}
void stock_over_restarts() {
    // What a second start of Druta finds: the card's words changed, the stock kept.
    std::optional<TimingStock> kept; unsigned saved = 0;
    const TimingStockStore store{[&](TimingStock& out) { if (kept) out = *kept; return kept.has_value(); }, [&](const TimingStock& s) { kept = s; ++saved; }};
    const auto device = card.device();
    const auto start = [&] { return TimingsService(Bench::api(), reinterpret_cast<dc_gpu*>(1), self, *device, store); };
    const auto stock_rc = [](TimingsService& s) { return timing_value(*s.initial_snapshot(), "RC"); };
    reset(); pstate = 8; memory = 324;
    { auto s = start(); (void)s.capture(); CHECK(!kept && !s.initial_snapshot()); } // idle words are no stock
    pstate = 0; memory = 3500;
    { auto s = start(); (void)s.capture(); CHECK(saved == 1 && kept->codename == "GK110B" && stock_rc(s) == 71u); CHECK(s.apply(s.preview({{"RC", 60}})).ok && saved == 1); }
    { auto s = start(); CHECK(timing_value(s.capture(), "RC") == 60u && stock_rc(s) == 71u && saved == 1);
        CHECK(s.restore_initial().ok && card.word("CONFIG0") == 0x18647247); }
    // A record of another chip does not fit; the present words take its place.
    kept->codename = "GM204"; kept->words[0].second = 1;
    { auto s = start(); (void)s.capture(); CHECK(stock_rc(s) == 71u && saved == 2 && kept->codename == "GK110B"); }
    // A register the record lacks joins it. One that does not answer costs neither the record nor the others.
    kept->words.pop_back(); card.set("CONFIG0", 0x18647200 | 60);
    { auto s = start(); (void)s.capture(); CHECK(stock_rc(s) == 71u && saved == 3 && kept->words.size() == 3); }
    const auto all = card.words; card.words.pop_back();
    { auto s = start(); (void)s.capture(); CHECK(stock_rc(s) == 71u && !timing_value(*s.initial_snapshot(), "FAW") && saved == 3 && kept->words.size() == 3);
        card.words = all; (void)s.capture(); CHECK(stock_rc(s) == 71u && timing_value(*s.initial_snapshot(), "FAW") && saved == 3);
        CHECK(s.restore_initial().ok && card.word("CONFIG0") == 0x18647247); }
}
}
int main() {
    self.size = sizeof(self); self.nvapi_ok = self.nvapi_selected = 1; self.nvapi_handle = 42;
    std::memcpy(self.slot, "0000:02:00.0", sizeof("0000:02:00.0"));
    reading(); performance_state(); writing(); going_back(); stock_over_restarts();
    std::printf("timings_service_test: %u checks passed\n", checks);
}
