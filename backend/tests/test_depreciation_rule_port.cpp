/**
 * The depreciation DI seam: discovery, the manifest/code cross-check, feature
 * discovery, and the election arithmetic against SYNTHETIC figures.
 *
 * @author Olumuyiwa Oluwasanmi
 *
 * WHY THE NUMBERS HERE ARE OBVIOUSLY FAKE. The shipped manifest is deliberately
 * unverified and therefore serves no tax year, so a test that asserted a real
 * §179 ceiling would be asserting a figure nobody had sourced -- and it would
 * fail the next time Congress moved one, which is not a defect in this code. So
 * the fixtures use round, impossible numbers (a $100,000 ceiling, a 50% bonus,
 * an $11,000 §280F cap) chosen so each limit BINDS VISIBLY and the ordering
 * §179 -> bonus -> MACRS -> §280F can be read off the result by hand.
 *
 * WHAT THIS PINS, each with a positive control beside it, because a loader that
 * refuses everything passes a suite that only checks refusals:
 *   - a well-formed plugin loads AND its features are discoverable;
 *   - a manifest whose `features` disagree with the code is REFUSED whole;
 *   - an unknown feature name is refused rather than ignored;
 *
 * THE REFUSAL ARMS RUN IN THEIR OWN PROCESSES, and that is forced rather than
 * stylistic: `loadDepreciationRules()` is deliberately load-once, so a second
 * fixture in the same process would be answered from the first one's cache and
 * the arm would pass without loading anything. `main` re-executes itself with a
 * mode argument for each, which is also the only way to prove the cache is
 * per-process rather than per-call.
 *   - an unverified year is invisible, and asking for it is an error naming the
 *     years that exist;
 *   - §280F caps the first-year TOTAL, not any one component;
 *   - the GVWR exemption removes that cap, which is the single most
 *     consequential branch in the plugin.
 */
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

import std;
import depreciation_rule_port;

namespace dep = mortgage_calculator::depreciation;
namespace fs = std::filesystem;

namespace {

int failures = 0;

void check(bool ok, std::string_view what) {
    std::printf("%s: %.*s\n", ok ? "PASS" : "FAIL", static_cast<int>(what.size()), what.data());
    if (!ok) { ++failures; }
}

/// The built plugin, wherever ctest is run from.
[[nodiscard]] auto builtPluginDir() -> fs::path {
    // The test binary sits at <build>/; the plugins at <build>/lib/sensen/depreciation.
    return fs::current_path() / "lib" / "sensen" / "depreciation";
}

void writeText(const fs::path& file, std::string_view text) {
    fs::create_directories(file.parent_path());
    std::ofstream out{file, std::ios::binary | std::ios::trunc};
    out << text;
}

}  // namespace

/// One refusal fixture: a manifest that should be rejected, and the text the
/// refusal must contain. Run in a child process; see the header comment.
struct RefusalCase {
    std::string_view mode;
    std::string_view manifest;
    std::string_view must_contain;
};

constexpr RefusalCase kRefusals[] = {
    {.mode = "--bad-features",
     .manifest = R"JSON({"plugin":"x","abi":1,"library":"section179_us_federal.so",
       "features":["section_179"],"years":[]})JSON",
     .must_contain = "!= implemented"},
    {.mode = "--unknown-feature",
     .manifest = R"JSON({"plugin":"x","abi":1,"library":"section179_us_federal.so",
       "features":["section_179","carbon_credit"],"years":[]})JSON",
     .must_contain = "unknown feature"},
    {.mode = "--wrong-abi",
     .manifest = R"JSON({"plugin":"x","abi":99,"library":"section179_us_federal.so",
       "features":["section_179"],"years":[]})JSON",
     .must_contain = "manifest ABI"},
    {.mode = "--no-library",
     .manifest = R"JSON({"plugin":"x","abi":1,"features":["section_179"],"years":[]})JSON",
     .must_contain = "names no `library`"},
};

/// Run one refusal fixture: expects zero plugins loaded and a refusal whose text
/// contains the given marker.
[[nodiscard]] int runRefusal(const RefusalCase& c, const fs::path& library) {
    const auto dir = fs::temp_directory_path() / "ofc_dep_port_refusal" / std::string{c.mode.substr(2)};
    fs::remove_all(dir);
    fs::create_directories(dir);
    fs::copy_file(library, dir / "section179_us_federal.so", fs::copy_options::overwrite_existing);
    writeText(dir / "plugin.manifest.json", c.manifest);
#if defined(_WIN32)
    _putenv_s("OFC_DEPRECIATION_PLUGINS_DIR", dir.string().c_str());
#else
    ::setenv("OFC_DEPRECIATION_PLUGINS_DIR", dir.string().c_str(), 1);
#endif
    const auto& report = dep::loadDepreciationRules();
    bool found = false;
    for (const auto& r : report.refusals) {
        std::printf("  refusal: %s\n", r.c_str());
        if (r.find(c.must_contain) != std::string::npos) { found = true; }
    }
    check(report.loaded.empty(), "the malformed plugin loads nothing");
    check(found, "and the refusal names the reason");
    check(dep::availableFeatures().empty(), "so no feature is advertised");
    return failures == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    const auto plugin_dir = builtPluginDir();
    const auto library = plugin_dir / "section179_us_federal.so";
    if (!fs::exists(library)) {
        std::printf("SKIP: %s not built; nothing to load\n", library.string().c_str());
        return 0;
    }

    // THE SHIPPED MANIFEST, in its own process: the production path. It must
    // LOAD and advertise its features while serving NO tax year, because every
    // row in it is `verified: false`. That combination is the whole design --
    // the engine can answer "section_179 is installed" truthfully while
    // refusing every year until someone sources one -- and it is worth
    // measuring rather than deriving from the fixtures.
    if (argc > 1 && std::string_view{argv[1]} == "--shipped") {
#if defined(_WIN32)
        _putenv_s("OFC_DEPRECIATION_PLUGINS_DIR", plugin_dir.string().c_str());
#else
        ::setenv("OFC_DEPRECIATION_PLUGINS_DIR", plugin_dir.string().c_str(), 1);
#endif
        const auto& shipped = dep::loadDepreciationRules();
        for (const auto& r : shipped.refusals) { std::printf("  refusal: %s\n", r.c_str()); }
        check(shipped.loaded.size() == 1, "the shipped plugin loads");
        check(shipped.refusals.empty(), "with no refusal: its manifest matches its code");
        check(dep::availableFeatures().size() == 4, "and advertises all four features");
        const std::vector<dep::Feature> any{dep::Feature::Section179};
        bool any_year = false;
        for (int y = 2000; y <= 2100; ++y) {
            if (dep::ruleSetFor(y, any) != nullptr) { any_year = true; }
        }
        check(!any_year, "yet serves NO tax year, because every shipped row is unverified");
        return failures == 0 ? 0 : 1;
    }

    // A CHILD RUN: one refusal fixture, in its own process.
    if (argc > 1) {
        const std::string_view mode{argv[1]};
        for (const auto& c : kRefusals) {
            if (c.mode == mode) { return runRefusal(c, library); }
        }
        std::printf("FAIL: unknown mode %s\n", argv[1]);
        return 1;
    }

    // A private fixture tree, so the test never depends on what the machine has
    // installed and never writes into the build's own plugin directory.
    const auto root = fs::temp_directory_path() / "ofc_dep_port_fixture";
    fs::remove_all(root);

    const auto good = root / "good";
    fs::create_directories(good);
    fs::copy_file(library, good / "section179_us_federal.so", fs::copy_options::overwrite_existing);
    writeText(good / "section179_us_federal.manifest.json", R"JSON({
  "plugin": "section179_us_federal",
  "abi": 1,
  "library": "section179_us_federal.so",
  "features": ["section_179", "bonus_depreciation", "luxury_auto_cap", "gvwr_exemption"],
  "gvwr_threshold_pounds": 6000,
  "listed_property_business_use_floor": 0.5,
  "years": [
    { "year": 4242, "verified": true,
      "section_179_limit": 100000, "phase_out_threshold": 500000, "bonus_percent": 50,
      "luxury_first_year_without_bonus": 9000, "luxury_first_year_with_bonus": 11000,
      "source": "SYNTHETIC fixture figures, not law" },
    { "year": 4243, "verified": false,
      "section_179_limit": 1, "phase_out_threshold": 1, "bonus_percent": 1,
      "luxury_first_year_without_bonus": 1, "luxury_first_year_with_bonus": 1,
      "source": "deliberately unverified" }
  ]
})JSON");

#if defined(_WIN32)
    _putenv_s("OFC_DEPRECIATION_PLUGINS_DIR", good.string().c_str());
#else
    ::setenv("OFC_DEPRECIATION_PLUGINS_DIR", good.string().c_str(), 1);
#endif

    const auto& report = dep::loadDepreciationRules();
    for (const auto& r : report.refusals) { std::printf("  refusal: %s\n", r.c_str()); }
    check(report.loaded.size() == 1, "the well-formed plugin loads");
    check(report.refusals.empty(), "and is refused for nothing");

    // FEATURE DISCOVERY.
    const auto features = dep::availableFeatures();
    check(features.size() == 4, "four features are discoverable");
    check(dep::hasFeature(dep::Feature::Section179), "section_179 is reported installed");
    check(dep::hasFeature(dep::Feature::GvwrExemption), "gvwr_exemption is reported installed");
    check(dep::parseFeature("section_179").has_value(), "a known feature name parses");
    check(!dep::parseFeature("carbon_credit").has_value(), "an unknown feature name does not");

    // AN UNVERIFIED YEAR IS INVISIBLE.
    const std::vector<dep::Feature> want{dep::Feature::Section179};
    const auto* rules = dep::ruleSetFor(4242, want);
    check(rules != nullptr, "the verified fixture year resolves to a rule set");
    check(dep::ruleSetFor(4243, want) == nullptr, "the UNVERIFIED year resolves to nothing");
    check(dep::ruleSetFor(1999, want) == nullptr, "a year with no row at all resolves to nothing");

    if (rules != nullptr) {
        const auto years = rules->supportedYears();
        check(years.size() == 1 && years.front() == 4242,
              "supportedYears reports only the verified row");

        // §280F BINDS ON THE TOTAL. cost 60,000, full business use:
        //   §179 100,000 ceiling -> takes all 60,000, bonus 0, MACRS 0, total 60,000
        //   cap without bonus is 9,000, so the first year is 9,000.
        const auto car = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 60'000.0, .kind = dep::PropertyKind::PassengerVehicle,
            .business_use_fraction = 1.0, .total_placed_in_service = 60'000.0,
            .elect_section_179 = true, .elect_bonus = true});
        check(car.has_value(), "a passenger vehicle evaluates");
        if (car.has_value()) {
            check(car->section_179 == 60'000.0, "§179 absorbs the whole cost under the ceiling");
            check(car->luxury_cap_applied.has_value(), "§280F applied");
            check(car->first_year_total == 9'000.0, "and capped the first-year TOTAL at 9,000");
            check(car->remaining_basis == 51'000.0, "the rest carries forward as basis");
        }

        // THE GVWR EXEMPTION REMOVES THE CAP -- same figures, heavy vehicle.
        const auto truck = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 60'000.0, .kind = dep::PropertyKind::HeavyVehicle,
            .business_use_fraction = 1.0, .total_placed_in_service = 60'000.0,
            .elect_section_179 = true, .elect_bonus = true});
        check(truck.has_value(), "a heavy vehicle evaluates");
        if (truck.has_value()) {
            check(!truck->luxury_cap_applied.has_value(), "§280F does NOT apply over 6,000 lb");
            check(truck->first_year_total == 60'000.0, "so the whole election lands in year one");
        }

        // THE ORDER IS §179 THEN BONUS THEN MACRS. cost 150,000 against a
        // 100,000 ceiling: §179 100,000, bonus 50% of the remaining 50,000 =
        // 25,000, MACRS 20% of the remaining 25,000 = 5,000.
        const auto kit = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 150'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 150'000.0,
            .elect_section_179 = true, .elect_bonus = true});
        check(kit.has_value(), "equipment above the ceiling evaluates");
        if (kit.has_value()) {
            check(kit->section_179 == 100'000.0, "§179 takes its ceiling first");
            check(kit->bonus == 25'000.0, "bonus takes 50% of what §179 left");
            check(kit->macrs_first_year == 5'000.0, "MACRS takes 20% of what bonus left");
            check(kit->first_year_total == 130'000.0, "and the total is the three summed");
        }

        // THE PHASE-OUT REDUCES THE CEILING DOLLAR FOR DOLLAR. 560,000 placed
        // against a 500,000 threshold is 60,000 of excess, so the ceiling falls
        // from 100,000 to 40,000.
        const auto phased = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 90'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 560'000.0,
            .elect_section_179 = true, .elect_bonus = false});
        check(phased.has_value() && phased->section_179 == 40'000.0,
              "the investment phase-out cuts the §179 ceiling dollar for dollar");

        // BELOW HALF BUSINESS USE, §179 IS UNAVAILABLE ON A VEHICLE.
        const auto part_time = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 60'000.0, .kind = dep::PropertyKind::PassengerVehicle,
            .business_use_fraction = 0.4, .total_placed_in_service = 60'000.0,
            .elect_section_179 = true, .elect_bonus = true});
        check(part_time.has_value() && part_time->section_179 == 0.0 && part_time->bonus == 0.0,
              "below the 50% floor neither §179 nor bonus is taken");

        // AN UNSOURCED YEAR IS AN ERROR THAT NAMES WHAT EXISTS.
        const auto missing = rules->evaluate(dep::ElectionInput{
            .tax_year = 4243, .cost = 1'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 1'000.0});
        check(!missing.has_value(), "an unverified year is refused");
        check(!missing.has_value() && missing.error().contains("4242"),
              "and the refusal names the year it does have");
    }

    // THE REFUSAL ARMS, each in a fresh process so the load-once cache cannot
    // answer for a fixture it never saw.
    for (const auto& c : kRefusals) {
        const auto cmd = std::format("\"{}\" {}", argv[0], c.mode);
        const int rc = std::system(cmd.c_str());
        check(rc == 0, std::format("refusal arm {} passed in its own process", c.mode));
    }
    {
        const auto cmd = std::format("\"{}\" --shipped", argv[0]);
        check(std::system(cmd.c_str()) == 0, "the SHIPPED manifest loads and serves no year");
    }

    std::printf("\n%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
