/**
 * IRC §179 expensing and §168(k) bonus depreciation, as a discovered DI plugin.
 *
 * @author Olumuyiwa Oluwasanmi
 *
 * THE ARITHMETIC IS HERE; THE STATUTE IS IN `manifest.json`. Every ceiling moves
 * annually and each needs a citation, so the year table is data this plugin
 * reads at load time and a year is added by sourcing it rather than by editing
 * C++. A row whose `verified` is not true is REFUSED: an unconfirmed tax figure
 * must not reach a caller, and `supportedYears()` reporting a year it cannot
 * stand behind would be worse than reporting none.
 *
 * A FIGURE IS A LIST OF AUTHORITIES AND SUPERSESSION IS EXPLICIT. Rev. Proc.
 * 2024-40 § 4.25 published the 2025 § 179 ceiling as $1,250,000; OBBBA § 70306
 * overrode it to $2,500,000 for that same tax year, four months in. Both
 * statements remain true OF THEIR OWN DOCUMENTS, which is why the superseded one
 * stays in the manifest wearing a `superseded_by` rather than being deleted --
 * deleting it loses the reason the live figure disagrees with the revenue
 * procedure a reader will find first. Exactly one live citation per figure is
 * required and anything else is refused as ambiguous, so a half-finished update
 * cannot resolve to whichever happened to parse first.
 *
 * THE ORDER IS THE RULE, and getting it wrong changes the answer rather than the
 * presentation. §179 is elected FIRST against cost, because it is a dollar
 * ceiling and applying it after a percentage would waste it; bonus then applies
 * to what §179 left, because §168(k) operates on remaining basis; MACRS takes
 * the rest. §280F then caps the FIRST-YEAR TOTAL of all three for a passenger
 * automobile -- it is not a cap on any one of them, which is the mistake that
 * makes a calculator overstate the first year by the bonus amount.
 *
 * THE BONUS PERCENTAGE TURNS ON THE ACQUISITION DATE, NOT THE TAX YEAR. OBBBA
 * § 70301(c)(1) applies the permanent 100% allowance to property "acquired after
 * January 19, 2025"; property acquired on or before that date stays under former
 * § 168(k)(6), which was 40% for 2025. Two identical trucks placed in service the
 * same week therefore carry different percentages, so the manifest holds a
 * SCHEDULE per year and this plugin refuses to pick a branch when the caller did
 * not say when the property was acquired.
 *
 * WHAT IT DOES NOT MODEL, stated because a number shaped like a tax calculation
 * invites being used as one: the §179 business-income limitation (the deduction
 * cannot exceed aggregate active business income, and the excess carries
 * forward); state conformity, which for §168(k) is a patchwork and for §179 has
 * its own lower ceilings in several states; the mid-quarter convention; §280F
 * recapture when business use later falls below half; the § 168(k)(10) election
 * to take 40% (60% for longer-production property) instead of 100% in the first
 * taxable year ending after January 19, 2025; and the first-year half-year
 * convention on the MACRS remainder, which this reports at the 20% five-year
 * rate the caller's own schedule uses rather than re-deriving.
 */
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

import std;

import fastjson;
import depreciation_rule_port;

namespace dep = mortgage_calculator::depreciation;
namespace fs = std::filesystem;

namespace {

/// One §168(k) percentage and the earliest acquisition date it applies to.
struct BonusBranch {
    std::chrono::year_month_day from{};
    double percent{0.0};
    /// A branch may be unverified on its own while the rest of the year is
    /// sourced -- the 2026 legacy 20% is derived arithmetic, not a printed
    /// figure, so it refuses rather than serving.
    bool verified{false};
    std::string authority{};
    std::string why_unverified{};
};

/// One sourced tax year. Absent or ambiguous figures are a refusal, not a zero.
struct YearRow {
    double section_179_limit{0.0};
    double phase_out_threshold{0.0};
    double section_179_suv_cap{0.0};
    double luxury_without_bonus{0.0};
    double luxury_with_bonus{0.0};
    /// Descending by `from`, so the first branch whose date is reached wins.
    std::vector<BonusBranch> bonus{};
    /// `figure name -> authority id that supplied it`, carried into the result
    /// so a caller can show where each number came from.
    std::map<std::string, std::string> provenance{};
    /// Human-readable supersessions applied while resolving this row.
    std::vector<std::string> supersessions{};
};

struct Table {
    std::map<int, YearRow> years{};
    double gvwr_threshold_pounds{6000.0};
    double suv_gvwr_ceiling_pounds{14000.0};
    double business_use_floor{0.5};
    /// Why a year present in the manifest did not make it into `years`. Carried
    /// so a refusal can name the defect instead of reporting the year missing.
    std::map<int, std::string> rejected{};
};

[[nodiscard]] auto readText(const fs::path& file) -> std::optional<std::string> {
    std::ifstream in{file, std::ios::binary};
    if (!in) { return std::nullopt; }
    std::ostringstream buf;
    buf << in.rdbuf();
    return buf.str();
}

[[nodiscard]] auto memberAt(const fastjson::json_value& obj, std::string_view key)
    -> const fastjson::json_value* {
    if (!obj.is_object()) { return nullptr; }
    const auto& o = obj.as_object();
    const auto it = o.find(std::string{key});
    if (it == o.end()) { return nullptr; }
    return &it->second;
}

[[nodiscard]] auto numberAt(const fastjson::json_value& obj, std::string_view key) -> std::optional<double> {
    const auto* v = memberAt(obj, key);
    if (v == nullptr || !v->is_number()) { return std::nullopt; }
    return v->as_number();
}

[[nodiscard]] auto stringAt(const fastjson::json_value& obj, std::string_view key) -> std::optional<std::string> {
    const auto* v = memberAt(obj, key);
    if (v == nullptr || !v->is_string()) { return std::nullopt; }
    return std::string{v->as_string()};
}

[[nodiscard]] auto boolAt(const fastjson::json_value& obj, std::string_view key) -> std::optional<bool> {
    const auto* v = memberAt(obj, key);
    if (v == nullptr || !v->is_boolean()) { return std::nullopt; }
    return v->as_boolean();
}

/// `YYYY-MM-DD` only, and only when the result is a real calendar date. A
/// silently wrong date would move the bonus percentage, so `2025-02-30` is
/// rejected rather than normalised.
[[nodiscard]] auto parseDate(std::string_view text) -> std::optional<std::chrono::year_month_day> {
    int y = 0;
    unsigned m = 0;
    unsigned d = 0;
    if (text.size() != 10 || text[4] != '-' || text[7] != '-') { return std::nullopt; }
    const auto num = [&](std::size_t at, std::size_t len, auto& into) {
        int acc = 0;
        for (std::size_t i = at; i < at + len; ++i) {
            if (text[i] < '0' || text[i] > '9') { return false; }
            acc = acc * 10 + (text[i] - '0');
        }
        into = static_cast<std::remove_reference_t<decltype(into)>>(acc);
        return true;
    };
    if (!num(0, 4, y) || !num(5, 2, m) || !num(8, 2, d)) { return std::nullopt; }
    const std::chrono::year_month_day ymd{std::chrono::year{y}, std::chrono::month{m}, std::chrono::day{d}};
    if (!ymd.ok()) { return std::nullopt; }
    return ymd;
}

struct Resolved {
    double value{0.0};
    std::string authority{};
    /// Each superseded citation, rendered for the audit note.
    std::vector<std::string> superseded{};
};

/// THE SUPERSESSION RULE, in one place. A citation carrying a non-null
/// `superseded_by` is out of the running; of those remaining there must be
/// EXACTLY ONE. Zero means the figure has been superseded with no replacement
/// supplied, which is a half-finished update; more than one means two live
/// authorities disagree and nothing in the data says which governs. Both refuse,
/// because picking either would be a guess wearing a citation.
[[nodiscard]] auto resolveFigure(const fastjson::json_value& figures, std::string_view key,
                                 std::string& why) -> std::optional<Resolved> {
    const auto* arr = memberAt(figures, key);
    if (arr == nullptr || !arr->is_array()) {
        why = std::format("figure `{}` is missing or not an array of citations", key);
        return std::nullopt;
    }
    Resolved out{};
    int live = 0;
    for (const auto& cite : arr->as_array()) {
        if (!cite.is_object()) {
            why = std::format("figure `{}` has a non-object citation", key);
            return std::nullopt;
        }
        const auto value = numberAt(cite, "value");
        const auto authority = stringAt(cite, "authority");
        if (!value.has_value() || !authority.has_value()) {
            why = std::format("figure `{}` has a citation without both `value` and `authority`", key);
            return std::nullopt;
        }
        const auto* sup = memberAt(cite, "superseded_by");
        const bool is_superseded = sup != nullptr && sup->is_string() && !sup->as_string().empty();
        if (is_superseded) {
            out.superseded.push_back(std::format("{} of {} superseded by {}", value.value(),
                                                 authority.value(), std::string{sup->as_string()}));
            continue;
        }
        ++live;
        out.value = value.value();
        out.authority = authority.value();
    }
    if (live != 1) {
        why = std::format("figure `{}` has {} live citations; exactly one is required (the rest must "
                          "carry `superseded_by`)",
                          key, live);
        return std::nullopt;
    }
    return out;
}

/// Parse the manifest's year table. A row that is not `verified`, or whose
/// figures do not resolve to exactly one live authority each, is rejected with a
/// recorded reason -- so an unsourced year does not exist as far as callers are
/// concerned, and a BROKEN one can still say why.
[[nodiscard]] auto loadTable(const fs::path& manifest) -> Table {
    Table t{};
    const auto text = readText(manifest);
    if (!text.has_value()) { return t; }
    auto parsed = fastjson::parse(text.value());
    if (!parsed.has_value() || !parsed.value().is_object()) { return t; }
    const auto& root = parsed.value();
    if (const auto g = numberAt(root, "gvwr_threshold_pounds"); g.has_value()) {
        t.gvwr_threshold_pounds = g.value();
    }
    if (const auto c = numberAt(root, "suv_gvwr_ceiling_pounds"); c.has_value()) {
        t.suv_gvwr_ceiling_pounds = c.value();
    }
    if (const auto f = numberAt(root, "listed_property_business_use_floor"); f.has_value()) {
        t.business_use_floor = f.value();
    }
    const auto* years = memberAt(root, "years");
    if (years == nullptr || !years->is_array()) { return t; }

    for (const auto& entry : years->as_array()) {
        if (!entry.is_object()) { continue; }
        const auto year = numberAt(entry, "year");
        if (!year.has_value()) { continue; }
        const int y = static_cast<int>(year.value());
        const auto verified = boolAt(entry, "verified");
        if (!verified.has_value() || !verified.value()) {
            // AN INERT ROW SAYS WHAT IT IS WAITING FOR. "Not verified" tells a caller nothing
            // actionable; "the § 280F pair for 2027 is not published yet" tells them to stop
            // looking. A year is most often half-sourced rather than unknown -- 2027's § 179
            // figures were published a year before its passenger-automobile ceilings -- so the
            // reason is the useful part of the refusal.
            t.rejected.insert_or_assign(
                y, stringAt(entry, "unverified_reason")
                       .value_or("the row is not marked `verified`"));
            continue;
        }
        const auto* figures = memberAt(entry, "figures");
        if (figures == nullptr || !figures->is_object()) {
            t.rejected.insert_or_assign(y, "the row has no `figures` object");
            continue;
        }

        YearRow row{};
        bool ok = true;
        std::string why;
        const auto take = [&](std::string_view key, double& into) {
            if (!ok) { return; }
            const auto r = resolveFigure(*figures, key, why);
            if (!r.has_value()) {
                ok = false;
                return;
            }
            into = r->value;
            row.provenance.insert_or_assign(std::string{key}, r->authority);
            for (const auto& s : r->superseded) { row.supersessions.push_back(s); }
        };
        take("section_179_limit", row.section_179_limit);
        take("phase_out_threshold", row.phase_out_threshold);
        take("section_179_suv_cap", row.section_179_suv_cap);
        take("luxury_first_year_with_bonus", row.luxury_with_bonus);
        take("luxury_first_year_without_bonus", row.luxury_without_bonus);
        if (!ok) {
            t.rejected.insert_or_assign(y, why);
            continue;
        }

        const auto* schedule = memberAt(entry, "bonus_schedule");
        if (schedule == nullptr || !schedule->is_array() || schedule->as_array().empty()) {
            t.rejected.insert_or_assign(y, "the row has no `bonus_schedule` array");
            continue;
        }
        for (const auto& branch : schedule->as_array()) {
            if (!branch.is_object()) { continue; }
            const auto from = stringAt(branch, "acquired_on_or_after");
            const auto percent = numberAt(branch, "percent");
            if (!from.has_value() || !percent.has_value()) {
                ok = false;
                why = "a `bonus_schedule` branch lacks `acquired_on_or_after` or `percent`";
                break;
            }
            const auto date = parseDate(from.value());
            if (!date.has_value()) {
                ok = false;
                why = std::format("`acquired_on_or_after` of \"{}\" is not a YYYY-MM-DD calendar date",
                                  from.value());
                break;
            }
            const auto branch_verified = boolAt(branch, "verified");
            std::string unverified_why;
            if (!branch_verified.has_value() || !branch_verified.value()) {
                unverified_why = stringAt(branch, "derivation")
                                     .value_or("the branch is not marked `verified`");
            }
            row.bonus.push_back(BonusBranch{
                .from = date.value(),
                .percent = percent.value(),
                .verified = branch_verified.value_or(false),
                .authority = stringAt(branch, "authority").value_or("unattributed"),
                .why_unverified = unverified_why,
            });
        }
        if (!ok || row.bonus.empty()) {
            t.rejected.insert_or_assign(y, ok ? "the `bonus_schedule` has no usable branch" : why);
            continue;
        }
        // DESCENDING, so selection is "the first branch whose date is reached".
        std::ranges::sort(row.bonus, [](const BonusBranch& a, const BonusBranch& b) {
            return std::chrono::sys_days{a.from} > std::chrono::sys_days{b.from};
        });
        t.years.insert_or_assign(y, std::move(row));
    }
    return t;
}

/// The MACRS first-year rate for five-year property under the half-year
/// convention. Fixed because the caller's own schedule uses it; see the module
/// comment on what is not re-derived here.
constexpr double kMacrsFiveYearFirst = 0.20;

class Section179Rules final : public dep::RuleSet {
public:
    explicit Section179Rules(Table table) : table_{std::move(table)} {}

    [[nodiscard]] auto name() const -> std::string_view override { return "section179_us_federal"; }

    [[nodiscard]] auto features() const -> std::vector<dep::Feature> override {
        return {dep::Feature::Section179, dep::Feature::BonusDepreciation, dep::Feature::LuxuryAutoCap,
                dep::Feature::GvwrExemption, dep::Feature::SuvSection179Cap};
    }

    [[nodiscard]] auto supportedYears() const -> std::vector<int> override {
        std::vector<int> out;
        out.reserve(table_.years.size());
        for (const auto& [year, _] : table_.years) { out.push_back(year); }
        return out;
    }

    [[nodiscard]] auto evaluate(const dep::ElectionInput& in) const
        -> std::expected<dep::ElectionResult, std::string> override {
        const auto row_it = table_.years.find(in.tax_year);
        if (row_it == table_.years.end()) {
            std::string have;
            for (const auto& [y, _] : table_.years) {
                if (!have.empty()) { have += ", "; }
                have += std::to_string(y);
            }
            // A year PRESENT but rejected names its defect: "no sourced figures"
            // would send a reader looking for a missing row that is right there.
            const auto bad = table_.rejected.find(in.tax_year);
            if (bad != table_.rejected.end()) {
                return std::unexpected(std::format(
                    "tax year {} is present in the manifest but was refused: {}. This rule set serves "
                    "[{}].",
                    in.tax_year, bad->second, have.empty() ? "none" : have));
            }
            return std::unexpected(std::format(
                "no sourced figures for tax year {}; this rule set covers [{}]. Every §179 and §280F "
                "ceiling is statutory and moves annually, so an unsourced year is refused rather than "
                "extrapolated -- add a verified row to the plugin manifest.",
                in.tax_year, have.empty() ? "none" : have));
        }
        if (!(in.cost > 0.0)) { return std::unexpected("cost must be positive"); }
        if (!(in.business_use_fraction > 0.0) || in.business_use_fraction > 1.0) {
            return std::unexpected("business_use_fraction must be in (0, 1]");
        }
        const auto& row = row_it->second;

        dep::ElectionResult out{};
        const double basis = in.cost * in.business_use_fraction;
        const bool is_vehicle = in.kind != dep::PropertyKind::OtherEquipment;
        // LISTED PROPERTY IS DEDUCTIBLE ONLY IN PROPORTION, and below half
        // business use §179 is unavailable entirely on a vehicle.
        const bool below_floor = is_vehicle && in.business_use_fraction < table_.business_use_floor;
        if (below_floor) {
            out.notes.push_back(std::format(
                "business use {:.0f}% is below the {:.0f}% floor for listed property, so §179 is "
                "unavailable and bonus is not taken",
                in.business_use_fraction * 100.0, table_.business_use_floor * 100.0));
        }

        // 0. THE §168(k) BRANCH, CHOSEN BY ACQUISITION DATE. Resolved before any
        //    arithmetic so an unanswerable request costs nothing and refuses
        //    with the reason rather than with a number.
        const BonusBranch* branch = nullptr;
        const bool bonus_matters = in.elect_bonus && !below_floor;
        if (bonus_matters) {
            if (!in.acquired_on.has_value()) {
                if (row.bonus.size() > 1) {
                    std::string branches;
                    for (const auto& b : row.bonus) {
                        if (!branches.empty()) { branches += "; "; }
                        branches += std::format("{:.0f}% for property acquired on or after {:%F}",
                                                b.percent, std::chrono::sys_days{b.from});
                    }
                    return std::unexpected(std::format(
                        "tax year {} has {} §168(k) branches and no acquisition date was supplied, so "
                        "the percentage cannot be determined: {}. OBBBA § 70301(c)(1) keys the "
                        "percentage to the acquisition date, not the placed-in-service year, and "
                        "§ 70301(c)(4) treats a written binding contract as the acquisition -- supply "
                        "`acquired_on` rather than letting a default choose between {:.0f}% and "
                        "{:.0f}%.",
                        in.tax_year, row.bonus.size(), branches, row.bonus.front().percent,
                        row.bonus.back().percent));
                }
                branch = &row.bonus.front();
            } else {
                const auto when = std::chrono::sys_days{in.acquired_on.value()};
                for (const auto& b : row.bonus) {
                    if (when >= std::chrono::sys_days{b.from}) {
                        branch = &b;
                        break;
                    }
                }
                if (branch == nullptr) {
                    return std::unexpected(std::format(
                        "no §168(k) branch covers property acquired {:%F} for tax year {}; the "
                        "earliest branch in the manifest starts {:%F}",
                        when, in.tax_year, std::chrono::sys_days{row.bonus.back().from}));
                }
            }
            if (!branch->verified) {
                return std::unexpected(std::format(
                    "the §168(k) branch that applies here is NOT verified and is therefore inert: {} "
                    "Supply a document that prints the figure and set `verified` true in the plugin "
                    "manifest; a derived percentage will not be served.",
                    branch->why_unverified));
            }
        }

        // 1. §179 FIRST, against a ceiling reduced dollar-for-dollar by total
        //    placements above the phase-out threshold.
        double remaining = basis;
        if (in.elect_section_179 && !below_floor) {
            const double placed = std::max(in.total_placed_in_service, in.cost);
            const double excess = std::max(0.0, placed - row.phase_out_threshold);
            const double ceiling = std::max(0.0, row.section_179_limit - excess);
            if (excess > 0.0) {
                out.notes.push_back(std::format(
                    "§179 ceiling reduced from {:.0f} to {:.0f}: placements of {:.0f} exceed the "
                    "phase-out threshold of {:.0f} dollar for dollar",
                    row.section_179_limit, ceiling, placed, row.phase_out_threshold));
            }
            out.section_179 = std::min(remaining, ceiling);

            // 1b. §179(b)(5)(A) THEN CAPS A SPORT UTILITY VEHICLE SEPARATELY.
            //     This is the cap that binds exactly what the GVWR exemption
            //     rescued from §280F: §179(b)(5)(B)(i)(II) defines an SUV as a
            //     vehicle NOT subject to §280F and rated at not more than
            //     14,000 lb. Without this branch a heavy SUV expenses in full.
            if (in.kind == dep::PropertyKind::HeavySuv && row.section_179_suv_cap > 0.0 &&
                out.section_179 > row.section_179_suv_cap) {
                out.suv_cap_applied = row.section_179_suv_cap;
                out.notes.push_back(std::format(
                    "§179(b)(5)(A) caps §179 at {:.0f} for a sport utility vehicle over {:.0f} lb and "
                    "not over {:.0f} lb GVWR; {:.0f} of the elected amount moves to bonus and MACRS "
                    "instead of being lost",
                    row.section_179_suv_cap, table_.gvwr_threshold_pounds,
                    table_.suv_gvwr_ceiling_pounds, out.section_179 - row.section_179_suv_cap));
                out.section_179 = row.section_179_suv_cap;
            }
            remaining -= out.section_179;
        }

        // 2. BONUS ON WHAT §179 LEFT, because §168(k) operates on remaining basis.
        if (bonus_matters && remaining > 0.0 && branch != nullptr) {
            out.bonus_percent_applied = branch->percent;
            out.bonus = remaining * (branch->percent / 100.0);
            remaining -= out.bonus;
            out.notes.push_back(std::format("§168(k) applied at {:.0f}% per {}", branch->percent,
                                            branch->authority));
        }

        // 3. MACRS TAKES THE REST.
        out.macrs_first_year = remaining * kMacrsFiveYearFirst;

        double first_year = out.section_179 + out.bonus + out.macrs_first_year;

        // 4. §280F CAPS THE FIRST-YEAR TOTAL -- not any one component. The GVWR
        //    exemption is why a heavy vehicle escapes it, and is the single most
        //    consequential branch in this file.
        if (in.kind == dep::PropertyKind::PassengerVehicle) {
            const double cap = (out.bonus > 0.0 ? row.luxury_with_bonus : row.luxury_without_bonus) *
                               in.business_use_fraction;
            if (cap > 0.0 && first_year > cap) {
                out.luxury_cap_applied = cap;
                out.notes.push_back(std::format(
                    "§280F caps the first year at {:.0f} for a passenger automobile (pro-rated for "
                    "{:.0f}% business use); {:.0f} of the elected amount is deferred to later years",
                    cap, in.business_use_fraction * 100.0, first_year - cap));
                first_year = cap;
            }
        } else if (in.kind == dep::PropertyKind::HeavySuv) {
            out.notes.push_back(std::format(
                "over {:.0f} lb GVWR, so §280F's passenger-automobile ceilings do not apply; "
                "§179(b)(5)(A) applies in their place",
                table_.gvwr_threshold_pounds));
        } else if (in.kind == dep::PropertyKind::ExemptWorkVehicle) {
            out.notes.push_back(
                "outside both §280F and the §179(b)(5)(B) sport utility vehicle definition -- a cargo "
                "bed of at least six feet, seating for more than nine behind the driver, a fully "
                "enclosed driver compartment, or a rating over the SUV ceiling -- so neither vehicle "
                "ceiling applies");
        }

        out.first_year_total = first_year;
        out.remaining_basis = std::max(0.0, basis - first_year);
        if (in.business_use_fraction < 1.0) {
            out.notes.push_back(std::format(
                "basis is {:.0f}, being {:.0f}% business use of a cost of {:.0f}", basis,
                in.business_use_fraction * 100.0, in.cost));
        }
        // THE AUDIT TRAIL TRAVELS WITH THE ANSWER. A figure that disagrees with
        // the revenue procedure a reader finds first needs to say why on the
        // spot, not in a comment in a file they will never open.
        for (const auto& s : row.supersessions) {
            out.notes.push_back(std::format("supersession applied: {}", s));
        }
        std::string sources;
        for (const auto& [figure, authority] : row.provenance) {
            if (!sources.empty()) { sources += ", "; }
            sources += std::format("{}={}", figure, authority);
        }
        if (!sources.empty()) { out.notes.push_back(std::format("authorities: {}", sources)); }
        return out;
    }

private:
    Table table_;
};

}  // namespace

// THE ONLY THREE SYMBOLS THIS LIBRARY EXPORTS. The build helper sets
// `CXX_VISIBILITY_PRESET hidden` so a plugin cannot leak its internals and a
// later plugin cannot accidentally bind to them -- which means the handshake
// entries have to be marked visible EXPLICITLY. Without this the library builds
// and links cleanly and the loader refuses it at run time with "exports no
// ofc_depreciation_rule_register"; the port's pre-dlopen ELF symbol check is
// what turns that into a named refusal instead of a silent "no rules installed".
#define OFC_DEPRECIATION_EXPORT __attribute__((visibility("default")))

extern "C" {

/// The handshake trio the port validates before any C++ object crosses over.
///
/// ALL THREE ARE FUNCTIONS, not variables, because that is what
/// `validatePluginHandshake` calls. Declaring the first two as `std::uint32_t`
/// and `std::uint64_t` objects links cleanly, exports cleanly, and SEGFAULTS on
/// load: the loader resolves the symbol and calls through it, so it jumps into
/// the middle of a data object. Returning the values from functions also keeps
/// `buildId()` out of static initialisation, where its ordering against the
/// port's own initialisers would be unspecified.
OFC_DEPRECIATION_EXPORT auto ofc_depreciation_rule_abi() noexcept -> std::uint32_t {
    return dep::kDepreciationRulePortAbi;
}

OFC_DEPRECIATION_EXPORT auto ofc_depreciation_rule_build_id() noexcept -> std::uint64_t {
    return dep::buildId();
}

OFC_DEPRECIATION_EXPORT void ofc_depreciation_rule_register(dep::Registrar& registrar) {
    registrar.add(std::make_unique<Section179Rules>(loadTable(registrar.manifestPath())));
}

}  // extern "C"
