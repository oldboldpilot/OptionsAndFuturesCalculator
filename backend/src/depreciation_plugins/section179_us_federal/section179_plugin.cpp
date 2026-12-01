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
 * THE ORDER IS THE RULE, and getting it wrong changes the answer rather than the
 * presentation. §179 is elected FIRST against cost, because it is a dollar
 * ceiling and applying it after a percentage would waste it; bonus then applies
 * to what §179 left, because §168(k) operates on remaining basis; MACRS takes
 * the rest. §280F then caps the FIRST-YEAR TOTAL of all three for a passenger
 * automobile -- it is not a cap on any one of them, which is the mistake that
 * makes a calculator overstate the first year by the bonus amount.
 *
 * WHAT IT DOES NOT MODEL, stated because a number shaped like a tax calculation
 * invites being used as one: the §179 business-income limitation (the deduction
 * cannot exceed aggregate active business income, and the excess carries
 * forward); state conformity, which for §168(k) is a patchwork and for §179 has
 * its own lower ceilings in several states; the mid-quarter convention; §280F
 * recapture when business use later falls below half; and the first-year
 * half-year convention on the MACRS remainder, which this reports at the 20%
 * five-year rate the caller's own schedule uses rather than re-deriving.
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

/// One sourced tax year. Absent fields are a refusal, not a zero.
struct YearRow {
    double section_179_limit{0.0};
    double phase_out_threshold{0.0};
    double bonus_percent{0.0};
    double luxury_without_bonus{0.0};
    double luxury_with_bonus{0.0};
};

struct Table {
    std::map<int, YearRow> years{};
    double gvwr_threshold_pounds{6000.0};
    double business_use_floor{0.5};
};

[[nodiscard]] auto readText(const fs::path& file) -> std::optional<std::string> {
    std::ifstream in{file, std::ios::binary};
    if (!in) { return std::nullopt; }
    std::ostringstream buf;
    buf << in.rdbuf();
    return buf.str();
}

[[nodiscard]] auto numberAt(const fastjson::json_value& obj, std::string_view key) -> std::optional<double> {
    const auto& o = obj.as_object();
    const auto it = o.find(std::string{key});
    if (it == o.end() || !it->second.is_number()) { return std::nullopt; }
    return it->second.as_number();
}

/// Parse the manifest's year table. A row missing a field, or not `verified`, is
/// skipped -- so an unsourced year simply does not exist as far as callers are
/// concerned.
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
    if (const auto f = numberAt(root, "listed_property_business_use_floor"); f.has_value()) {
        t.business_use_floor = f.value();
    }
    const auto& o = root.as_object();
    const auto years_it = o.find("years");
    if (years_it == o.end() || !years_it->second.is_array()) { return t; }
    for (const auto& entry : years_it->second.as_array()) {
        if (!entry.is_object()) { continue; }
        const auto& row = entry.as_object();
        const auto v = row.find("verified");
        if (v == row.end() || !v->second.is_boolean() || !v->second.as_boolean()) { continue; }
        const auto year = numberAt(entry, "year");
        const auto limit = numberAt(entry, "section_179_limit");
        const auto phase = numberAt(entry, "phase_out_threshold");
        const auto bonus = numberAt(entry, "bonus_percent");
        const auto lux_no = numberAt(entry, "luxury_first_year_without_bonus");
        const auto lux_yes = numberAt(entry, "luxury_first_year_with_bonus");
        if (!year.has_value() || !limit.has_value() || !phase.has_value() || !bonus.has_value() ||
            !lux_no.has_value() || !lux_yes.has_value()) {
            continue;
        }
        t.years.insert_or_assign(static_cast<int>(year.value()),
                                 YearRow{
                                     .section_179_limit = limit.value(),
                                     .phase_out_threshold = phase.value(),
                                     .bonus_percent = bonus.value(),
                                     .luxury_without_bonus = lux_no.value(),
                                     .luxury_with_bonus = lux_yes.value(),
                                 });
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
                dep::Feature::GvwrExemption};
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
        // LISTED PROPERTY IS DEDUCTIBLE ONLY IN PROPORTION, and below half
        // business use §179 is unavailable entirely on a vehicle.
        const double basis = in.cost * in.business_use_fraction;
        const bool is_vehicle = in.kind != dep::PropertyKind::OtherEquipment;
        const bool below_floor = is_vehicle && in.business_use_fraction < table_.business_use_floor;
        if (below_floor) {
            out.notes.push_back(std::format(
                "business use {:.0f}% is below the {:.0f}% floor for listed property, so §179 is "
                "unavailable and bonus is not taken",
                in.business_use_fraction * 100.0, table_.business_use_floor * 100.0));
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
            remaining -= out.section_179;
        }

        // 2. BONUS ON WHAT §179 LEFT, because §168(k) operates on remaining basis.
        if (in.elect_bonus && !below_floor && remaining > 0.0) {
            out.bonus = remaining * (row.bonus_percent / 100.0);
            remaining -= out.bonus;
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
        } else if (in.kind == dep::PropertyKind::HeavyVehicle) {
            out.notes.push_back(std::format(
                "over {:.0f} lb GVWR, so §280F's passenger-automobile ceilings do not apply",
                table_.gvwr_threshold_pounds));
        }

        out.first_year_total = first_year;
        out.remaining_basis = std::max(0.0, basis - first_year);
        if (in.business_use_fraction < 1.0) {
            out.notes.push_back(std::format(
                "basis is {:.0f}, being {:.0f}% business use of a cost of {:.0f}", basis,
                in.business_use_fraction * 100.0, in.cost));
        }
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
