/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "i2c_controls.h"
#include <memory>
#include <array>
#include <utility>

namespace druta::ui {
enum class I2cFamily : uint32_t { unknown, nct3933, ncp4206, up9512r, icx, mp2888,
    // Board layouts with several rails, all in i2c_board_voltage.cpp.
    mp29816, evga_classified, galax_hof, chl8318, vt1165, evga_kingpin, asus_rog };
inline bool i2c_board_family(I2cFamily family) { return family >= I2cFamily::mp29816; }
struct I2cField {
    std::string key, label, unit;
    std::optional<double> value, minimum, maximum, step;
    bool writable = false, stale = false, resettable = false;
    std::string reset_label = "Reset", detail;
    std::optional<double> start; // Where the slider begins while the rail is on Auto; lower values are allowed.
    std::vector<std::pair<std::string, double>> choices;
    std::optional<double> step_below; // the step below zero, where it is a coarser one
};
// A rail the board measures itself, read again on every poll. step_mv: the size of one reading step, 0 if unknown.
struct I2cLiveVoltage {
    std::string key, label;
    std::optional<double> mv;
    double step_mv = 0;
    bool stale = false;
    std::string note; // Why there is no voltage, with what the board answered.
};
struct ControllerView {
    bool readable = false, stale = false, capable = false, verified = false;
    bool owned = false, recovery = false, needs_verification = true;
    std::string name, message;
    std::vector<I2cField> fields;
    std::vector<std::pair<std::string, std::string>> readings;
    std::vector<I2cLiveVoltage> live;
};
struct ControllerOperatingPoint {
    int pstate = -1;
    std::optional<double> core_mhz, memory_mhz;
};
// Implemented by the selected-GPU session. Every transaction revalidates target
// pairing and packet geometry; the family-specific writers enforce their own
// volatile register contracts. No automatic retry of an uncertain SET.
class ControllerIo {
public:
    virtual ~ControllerIo() = default;
    virtual bool controller_bound() const = 0;
    virtual bool read_bytes(I2cRoute, uint8_t reg, size_t count, std::vector<uint8_t>& out) = 0;
    virtual bool write_bytes(I2cFamily, I2cRoute, uint8_t reg, const std::vector<uint8_t>& bytes) = 0;
    virtual std::optional<uint32_t> architecture() const = 0; // NVML generation enum (Ampere = 7).
    virtual std::optional<double> reference_mv() const = 0;
    virtual std::optional<double> core_clock_mhz() const = 0;
    // Present only while the selected GPU's V/F or clock hold is freshly
    // confirmed. P-state is mandatory; clocks may be diagnostic-only.
    virtual std::optional<ControllerOperatingPoint> operating_point() const { return {}; }
    virtual void sleep_ms(unsigned) = 0;
    // For board layouts, whose register map depends on the board maker and model.
    virtual uint32_t device() const { return 0; }    // PCI device id
    virtual uint32_t subsystem() const { return 0; } // PCI subsystem: vendor in the low half
    virtual bool read_indexed(I2cRoute, uint8_t, uint8_t&) { return false; } // CHL8318 register
    // One register on a page of an MP29816. Reading the page that is not selected takes a write to the page register,
    // so may_select() is only true while the user has I2C switched on.
    virtual bool read_paged(I2cRoute, uint8_t, uint8_t, size_t, std::vector<uint8_t>&) { return false; }
    virtual bool write_paged(I2cRoute, uint8_t, uint8_t, const std::vector<uint8_t>&) { return false; }
    virtual bool may_select() const { return true; }
    virtual std::string write_failure() const { return {}; } // why the last write failed, if known
    virtual std::optional<double> rail_limit_mv(unsigned) const { return {}; } // the most the GPU may ask for
};
struct ControllerContext { bool gate = false, xoc = false; };
struct ControllerRequest {
    std::string key;
    double value = 0;
    bool reset = false;
};
// Exact DAC command bytes. Configuration is an identity/scaling guard only;
// saved profiles never write it. Both zero encodings remain distinct.
struct Nct3933State { std::array<uint8_t,3> outputs{}; uint8_t configuration=0; };
struct Nct3933PlanState;
struct Nct3933ReceiptState;
struct Nct3933Plan { std::shared_ptr<const Nct3933PlanState> state; };
struct Nct3933Receipt { std::shared_ptr<Nct3933ReceiptState> state; };
// Semantic compound controls from released profiles. Disabled commands and
// independent performance-state offsets are retained, never scalarized.
struct Up9512rControl { std::array<int32_t,5> offsets_mv{}; bool enabled=false; };
struct Up9512rPlanState;
struct Up9512rReceiptState;
struct Up9512rPlan { std::shared_ptr<const Up9512rPlanState> state; };
struct Up9512rReceipt { std::shared_ptr<Up9512rReceiptState> state; };
struct Ncp4206State { bool enabled=false; uint8_t command=0; };
struct Ncp4206PlanState;
struct Ncp4206ReceiptState;
struct Ncp4206Plan { std::shared_ptr<const Ncp4206PlanState> state; };
struct Ncp4206Receipt { std::shared_ptr<Ncp4206ReceiptState> state; };
// Coarse profiles select a semantic offset, with recipe PAGE/scale where the
// protocol defines them. Drivers retain their own typed opaque packet guards.
struct OffsetProfileRequest { double mv=0; int page=-1,scale=-1; };
struct OffsetProfilePlanState { virtual ~OffsetProfilePlanState() = default; };
struct OffsetProfileReceiptState { virtual ~OffsetProfileReceiptState() = default; };
struct OffsetProfilePlan { std::shared_ptr<const OffsetProfilePlanState> state; };
struct OffsetProfileReceipt { std::shared_ptr<OffsetProfileReceiptState> state; };
// The rails of a board layout in a profile. No value: the setting the board has by itself.
using BoardVoltageValues = std::vector<std::pair<std::string, std::optional<double>>>;
struct BoardVoltagePlanState;
struct BoardVoltageReceiptState;
struct BoardVoltagePlan { std::shared_ptr<const BoardVoltagePlanState> state; };
struct BoardVoltageReceipt { std::shared_ptr<BoardVoltageReceiptState> state; };
// Complete semantic iCX presets use issued-field receipts. The session owns
// the separate floor-clock request and journals it before acquisition.
struct IcxControllerPlanState;
struct IcxControllerReceiptState;
struct IcxControllerPlan { std::shared_ptr<const IcxControllerPlanState> state; };
struct IcxControllerReceipt { std::shared_ptr<IcxControllerReceiptState> state; };
class ControllerDriver {
public:
    virtual ~ControllerDriver() = default;
    virtual bool probe() = 0; // Read-only identity/layout check.
    virtual ControllerView read(bool xoc) = 0;
    virtual std::vector<I2cLiveVoltage> live() { return {}; } // Read-only; only the measured voltages.
    virtual I2cResult verify(const ControllerContext&) = 0;
    virtual I2cResult apply(const ControllerRequest&, const ControllerContext&) = 0;
    virtual I2cResult restore() = 0;
    // Board layouts: every rail back to stock, also one that already had an offset or a fixed voltage when Druta
    // connected. raise_only does just the rails whose voltage rises, for the time before the clocks fall.
    virtual I2cResult reset_board(const ControllerContext&, bool raise_only) { (void)raise_only; return {false,false,false,"No stock settings known for this controller"}; }
    virtual bool owned() const = 0;
    virtual bool needs_clock_clamp() const { return false; }
    virtual I2cResult preview_icx(const std::vector<ControllerRequest>&,const ControllerContext&,IcxControllerPlan&) { return {false,false,false,"Exact iCX profile unavailable"}; }
    virtual I2cResult apply_icx(const IcxControllerPlan&,const ControllerContext&,const std::function<void(const IcxControllerReceipt&)>&) { return {false,false,false,"Exact iCX profile unavailable"}; }
    virtual I2cResult verify_icx(const IcxControllerPlan&) { return {false,false,false,"Exact iCX profile unavailable"}; }
    virtual I2cResult verify_icx(const IcxControllerReceipt&,bool=false) { return {false,false,false,"Exact iCX profile unavailable"}; }
    virtual I2cResult restore_icx(const IcxControllerReceipt&) { return {false,false,false,"Exact iCX profile unavailable"}; }

    virtual I2cResult capture_nct3933(Nct3933State&) { return {false,false,false,"Exact NCT3933 profile control unavailable"}; }
    virtual I2cResult preview_nct3933(const Nct3933State&,uint8_t,Nct3933Plan&) { return {false,false,false,"Exact NCT3933 profile control unavailable"}; }
    virtual I2cResult apply_nct3933(const Nct3933Plan&,const ControllerContext&,const std::function<void(const Nct3933Receipt&)>&) { return {false,false,false,"Exact NCT3933 profile control unavailable"}; }
    virtual I2cResult verify_nct3933(const Nct3933Plan&) { return {false,false,false,"Exact NCT3933 profile control unavailable"}; }
    virtual I2cResult verify_nct3933(const Nct3933Receipt&,bool=false) { return {false,false,false,"Exact NCT3933 profile control unavailable"}; }
    virtual I2cResult restore_nct3933(const Nct3933Receipt&) { return {false,false,false,"Exact NCT3933 profile control unavailable"}; }
    virtual I2cResult capture_up9512r(Up9512rControl&) { return {false,false,false,"Exact uP9512R profile control unavailable"}; }
    virtual I2cResult preview_up9512r(const Up9512rControl&,const ControllerContext&,Up9512rPlan&) { return {false,false,false,"Exact uP9512R profile control unavailable"}; }
    virtual I2cResult apply_up9512r(const Up9512rPlan&,const ControllerContext&,const std::function<void(const Up9512rReceipt&)>&) { return {false,false,false,"Exact uP9512R profile control unavailable"}; }
    virtual I2cResult verify_up9512r(const Up9512rPlan&) { return {false,false,false,"Exact uP9512R profile control unavailable"}; }
    virtual I2cResult verify_up9512r(const Up9512rReceipt&,bool=false) { return {false,false,false,"Exact uP9512R profile control unavailable"}; }
    virtual I2cResult restore_up9512r(const Up9512rReceipt&) { return {false,false,false,"Exact uP9512R profile control unavailable"}; }
    virtual I2cResult capture_ncp4206(Ncp4206State&) { return {false,false,false,"Exact NCP4206 profile control unavailable"}; }
    virtual I2cResult preview_ncp4206(const Ncp4206State&,bool,Ncp4206Plan&) { return {false,false,false,"Exact NCP4206 profile control unavailable"}; }
    virtual I2cResult apply_ncp4206(const Ncp4206Plan&,const ControllerContext&,const std::function<void(const Ncp4206Receipt&)>&) { return {false,false,false,"Exact NCP4206 profile control unavailable"}; }
    virtual I2cResult verify_ncp4206(const Ncp4206Plan&) { return {false,false,false,"Exact NCP4206 profile control unavailable"}; }
    virtual I2cResult verify_ncp4206(const Ncp4206Receipt&,bool=false) { return {false,false,false,"Exact NCP4206 profile control unavailable"}; }
    virtual I2cResult restore_ncp4206(const Ncp4206Receipt&) { return {false,false,false,"Exact NCP4206 profile control unavailable"}; }
    virtual I2cResult preview_offset_profile(const OffsetProfileRequest&,const ControllerContext&,OffsetProfilePlan&) { return {false,false,false,"Exact coarse offset profile unavailable"}; }
    virtual I2cResult apply_offset_profile(const OffsetProfilePlan&,const ControllerContext&,const std::function<void(const OffsetProfileReceipt&)>&) { return {false,false,false,"Exact coarse offset profile unavailable"}; }
    virtual I2cResult verify_offset_profile(const OffsetProfilePlan&) { return {false,false,false,"Exact coarse offset profile unavailable"}; }
    virtual I2cResult verify_offset_profile(const OffsetProfileReceipt&,bool=false) { return {false,false,false,"Exact coarse offset profile unavailable"}; }
    virtual I2cResult restore_offset_profile(const OffsetProfileReceipt&) { return {false,false,false,"Exact coarse offset profile unavailable"}; }
    // Board layouts. Unlike the profiles above these also start from a request Druta already holds, so one profile can
    // follow another. A profile's clocks belong between the two plans: the second lowers voltages.
    virtual I2cResult capture_board(BoardVoltageValues&,bool& /*requires_xoc*/) { return {false,false,false,"Board voltage profile unavailable"}; }
    virtual I2cResult preview_board(const BoardVoltageValues&,const ControllerContext&,BoardVoltagePlan& /*before_clocks*/,BoardVoltagePlan& /*after_clocks*/) { return {false,false,false,"Board voltage profile unavailable"}; }
    virtual I2cResult apply_board(const BoardVoltagePlan&,const ControllerContext&,const std::function<void(const BoardVoltageReceipt&)>&) { return {false,false,false,"Board voltage profile unavailable"}; }
    virtual I2cResult verify_board(const BoardVoltagePlan&) { return {false,false,false,"Board voltage profile unavailable"}; }
    virtual I2cResult verify_board(const BoardVoltageReceipt&,bool=false) { return {false,false,false,"Board voltage profile unavailable"}; }
    virtual I2cResult restore_board(const BoardVoltageReceipt&,const ControllerContext&) { return {false,false,false,"Board voltage profile unavailable"}; }
};
std::unique_ptr<ControllerDriver> make_nct3933(ControllerIo&, I2cRoute);
std::unique_ptr<ControllerDriver> make_ncp4206(ControllerIo&, I2cRoute);
std::unique_ptr<ControllerDriver> make_up9512r(ControllerIo&, I2cRoute);
std::unique_ptr<ControllerDriver> make_icx(ControllerIo&, I2cRoute);
std::unique_ptr<ControllerDriver> make_mp2888_offset(ControllerIo&, I2cRoute);
std::unique_ptr<ControllerDriver> make_board_voltage(ControllerIo&, I2cRoute, I2cFamily);
std::vector<I2cRoute> i2c_board_routes(I2cFamily); // where these boards carry their controllers
}
