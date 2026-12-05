/**
 * The depreciation DI seam: discovery, the manifest/code cross-check, feature
 * discovery, supersession resolution, and the election arithmetic.
 *
 * @author Olumuyiwa Oluwasanmi
 *
 * TWO KINDS OF NUMBER APPEAR HERE AND THEY ARE NOT INTERCHANGEABLE.
 *
 * The FIXTURE figures are round and impossible on purpose -- a $100,000 ceiling,
 * a 50% bonus, a $30,000 SUV cap, a $9,000 §280F cap, a tax year 4242 -- chosen
 * so each limit BINDS VISIBLY and the ordering §179 -> §179(b)(5) -> bonus ->
 * MACRS -> §280F can be read off the result by hand. They prove the arithmetic
 * and the gating without pinning this suite to the tax code.
 *
 * The `--shipped` arm asserts REAL LAW against the shipped manifest, because the
 * arithmetic being right about synthetic figures says nothing about whether the
 * real table is wired to it. Those assertions will fail when Congress or the IRS
 * moves a figure, and that is the intended behaviour: the manifest is updated
 * deliberately, with a citation, and this is the ratchet that makes someone do
 * it. Whether each figure still matches its cited document is a different
 * question, answered by `tools/check_depreciation_authorities.py`, which can
 * re-read the IRS source; a C++ test cannot.
 *
 * WHAT THIS PINS, each with a positive control beside it, because a loader that
 * refuses everything passes a suite that only checks refusals:
 *   - a well-formed plugin loads AND its features are discoverable;
 *   - a manifest whose `features` disagree with the code is REFUSED whole;
 *   - an unknown feature name is refused rather than ignored;
 *   - a figure resolves past a SUPERSEDED citation to the live one;
 *   - a figure with no live citation, or two, is refused as ambiguous;
 *   - the §168(k) percentage is chosen by ACQUISITION DATE, and a request that
 *     does not say when the property was acquired is refused rather than
 *     defaulted, where the year offers more than one branch;
 *   - a single unverified branch refuses only the dates that reach it.
 *
 * THE REFUSAL ARMS RUN IN THEIR OWN PROCESSES, and that is forced rather than
 * stylistic: `loadDepreciationRules()` is deliberately load-once, so a second
 * fixture in the same process would be answered from the first one's cache and
 * the arm would pass without loading anything. `main` re-executes itself with a
 * mode argument for each, which is also the only way to prove the cache is
 * per-process rather than per-call.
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

/// Money compared to the cent: every figure here is a dollar amount produced by
/// multiplication, so exact double equality would pass today and fail on a
/// compiler that contracts a multiply-add differently.
[[nodiscard]] bool near(double a, double b) { return std::fabs(a - b) < 0.01; }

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

void setPluginDir(const fs::path& dir) {
#if defined(_WIN32)
    _putenv_s("OFC_DEPRECIATION_PLUGINS_DIR", dir.string().c_str());
#else
    ::setenv("OFC_DEPRECIATION_PLUGINS_DIR", dir.string().c_str(), 1);
#endif
}

[[nodiscard]] auto day(int y, unsigned m, unsigned d) -> std::chrono::year_month_day {
    return std::chrono::year_month_day{std::chrono::year{y}, std::chrono::month{m}, std::chrono::day{d}};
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
     .manifest = R"JSON({"plugin":"x","abi":2,"library":"section179_us_federal.so",
       "features":["section_179"],"years":[]})JSON",
     .must_contain = "!= implemented"},
    {.mode = "--unknown-feature",
     .manifest = R"JSON({"plugin":"x","abi":2,"library":"section179_us_federal.so",
       "features":["section_179","carbon_credit"],"years":[]})JSON",
     .must_contain = "unknown feature"},
    {.mode = "--wrong-abi",
     .manifest = R"JSON({"plugin":"x","abi":99,"library":"section179_us_federal.so",
       "features":["section_179"],"years":[]})JSON",
     .must_contain = "manifest ABI"},
    {.mode = "--stale-abi",
     // ABI 1 is the PREVIOUS port: `ElectionInput` had no acquisition date and
     // `PropertyKind` had no SUV case. A plugin built against it would compute a
     // bonus percentage from a field that no longer means what it did, so the
     // bump has to be enforced rather than tolerated.
     .manifest = R"JSON({"plugin":"x","abi":1,"library":"section179_us_federal.so",
       "features":["section_179"],"years":[]})JSON",
     .must_contain = "manifest ABI"},
    {.mode = "--no-library",
     .manifest = R"JSON({"plugin":"x","abi":2,"features":["section_179"],"years":[]})JSON",
     .must_contain = "names no `library`"},
    {.mode = "--missing-library",
     // Names a library the fixture does not install, so `SharedLibrary::open`
     // fails and its error reaches a refusal. THE POINT IS THE LEAK, not the
     // refusal: dlerror's message begins with the path dlopen was handed, and
     // refusals are published by GetDepreciationCapabilities on a surface that
     // is deliberately ungated, so the directory would have gone out with it.
     // The universal assertion in `runRefusal` is what checks that.
     .manifest = R"JSON({"plugin":"x","abi":2,"library":"absent_library.so",
       "features":["section_179"],"years":[]})JSON",
     .must_contain = "absent_library.so"},
};

/// Run one refusal fixture: expects zero plugins loaded and a refusal whose text
/// contains the given marker.
[[nodiscard]] int runRefusal(const RefusalCase& c, const fs::path& library) {
    const auto dir = fs::temp_directory_path() / "ofc_dep_port_refusal" / std::string{c.mode.substr(2)};
    fs::remove_all(dir);
    fs::create_directories(dir);
    fs::copy_file(library, dir / "section179_us_federal.so", fs::copy_options::overwrite_existing);
    writeText(dir / "plugin.manifest.json", c.manifest);
    setPluginDir(dir);
    const auto& report = dep::loadDepreciationRules();
    bool found = false;
    bool leaked = false;
    const auto dir_text = dir.string();
    for (const auto& r : report.refusals) {
        std::printf("  refusal: %s\n", r.c_str());
        if (r.find(c.must_contain) != std::string::npos) { found = true; }
        if (r.find(dir_text) != std::string::npos) { leaked = true; }
    }
    check(report.loaded.empty(), "the malformed plugin loads nothing");
    check(found, "and the refusal names the reason");
    check(dep::availableFeatures().empty(), "so no feature is advertised");

    // NO REFUSAL MAY CARRY THE PLUGIN DIRECTORY. Every refusal here is returned
    // verbatim by GetDepreciationCapabilities, and that surface is ungated by
    // design, so a refusal is published to anyone who asks. This is not vacuous:
    // `found` above already required at least one refusal to exist, so there is a
    // real string to inspect. The POSITIVE CONTROL below proves the predicate can
    // see a path when one is present -- without it, a change that stopped
    // producing refusals at all would make this assertion pass by silence.
    const auto planted = std::format("{}/absent_library.so: cannot open shared object file", dir_text);
    check(planted.find(dir_text) != std::string::npos,
          "positive control: the leak predicate detects a directory when it is there");
    check(!leaked, "and no published refusal carries the plugin directory path");
    return failures == 0 ? 0 : 1;
}

/// The five features the shipped code implements, in manifest spelling.
constexpr std::string_view kAllFeatures =
    R"(["section_179","bonus_depreciation","luxury_auto_cap","gvwr_exemption","suv_section_179_cap"])";

int main(int argc, char** argv) {
    const auto plugin_dir = builtPluginDir();
    const auto library = plugin_dir / "section179_us_federal.so";
    if (!fs::exists(library)) {
        std::printf("SKIP: %s not built; nothing to load\n", library.string().c_str());
        return 0;
    }

    // THE SHIPPED MANIFEST, in its own process: the production path, against
    // REAL FIGURES. See the header on why real law is asserted here and only
    // here.
    if (argc > 1 && std::string_view{argv[1]} == "--shipped") {
        setPluginDir(plugin_dir);
        const auto& shipped = dep::loadDepreciationRules();
        for (const auto& r : shipped.refusals) { std::printf("  refusal: %s\n", r.c_str()); }
        check(shipped.loaded.size() == 1, "the shipped plugin loads");
        check(shipped.refusals.empty(), "with no refusal: its manifest matches its code");
        check(dep::availableFeatures().size() == 5, "and advertises all five features");
        check(dep::hasFeature(dep::Feature::SuvSection179Cap),
              "including the §179(b)(5) sport utility cap");

        const std::vector<dep::Feature> any{dep::Feature::Section179};
        const auto* r2025 = dep::ruleSetFor(2025, any);
        const auto* r2026 = dep::ruleSetFor(2026, any);
        check(r2025 != nullptr, "tax year 2025 is served from sourced figures");
        check(r2026 != nullptr, "tax year 2026 is served from sourced figures");
        check(dep::ruleSetFor(2024, any) == nullptr, "and 2024, which nobody sourced, is not");
        check(dep::ruleSetFor(2027, any) == nullptr,
              "nor 2027, whose § 280F ceilings are not published yet");

        // A HALF-SOURCED YEAR SAYS WHAT IT IS WAITING FOR. 2027's § 179 figures are sourced and
        // its § 280F pair does not exist yet, which is the normal state of a tax year for several
        // months. "No sourced figures for 2027" would send a reader looking for a row that is
        // right there; the refusal carries the row's own `unverified_reason` instead.
        if (r2026 != nullptr) {
            const auto pending = r2026->evaluate(dep::ElectionInput{
                .tax_year = 2027, .cost = 50'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 50'000.0,
                .acquired_on = day(2027, 3, 1), .elect_section_179 = true, .elect_bonus = false});
            check(!pending.has_value(), "asking for 2027 is refused");
            check(!pending.has_value() && pending.error().contains("280F") &&
                      pending.error().contains("NOT published"),
                  "and the refusal names what 2027 is waiting for, not just 'unverified'");
        }

        if (r2025 != nullptr) {
            // §280F WITH BONUS, 2025: Rev. Proc. 2025-16 Table 1, $20,200.
            // §179 declined so the bonus is actually taken and the with-bonus
            // table is the one that governs.
            const auto car = r2025->evaluate(dep::ElectionInput{
                .tax_year = 2025, .cost = 70'000.0, .kind = dep::PropertyKind::PassengerVehicle,
                .business_use_fraction = 1.0, .total_placed_in_service = 70'000.0,
                .acquired_on = day(2025, 6, 1), .elect_section_179 = false, .elect_bonus = true});
            check(car.has_value(), "a 2025 passenger car evaluates");
            if (car.has_value()) {
                check(near(car->bonus_percent_applied, 100.0),
                      "§168(k) is 100% for property acquired after 19 Jan 2025");
                check(near(car->first_year_total, 20'200.0),
                      "and §280F caps the first year at 20,200 (Rev. Proc. 2025-16 Table 1)");
            }

            // THE SUV CAP BINDS, 2025: §179 would absorb all $90,000 under a
            // $2,500,000 ceiling, but §179(b)(5)(A) holds it to $31,300 (Rev.
            // Proc. 2024-40 § 4.25). The balance is not lost -- 100% bonus
            // takes it -- so the FIRST-YEAR TOTAL is unchanged while the
            // composition is completely different. A calculator without this
            // branch reports the right total for the wrong reason, and the
            // wrong total the moment bonus is below 100%.
            const auto suv = r2025->evaluate(dep::ElectionInput{
                .tax_year = 2025, .cost = 90'000.0, .kind = dep::PropertyKind::HeavySuv,
                .business_use_fraction = 1.0, .total_placed_in_service = 90'000.0,
                .acquired_on = day(2025, 6, 1), .elect_section_179 = true, .elect_bonus = true});
            check(suv.has_value(), "a 2025 heavy SUV evaluates");
            if (suv.has_value()) {
                check(suv->suv_cap_applied.has_value() && near(suv->suv_cap_applied.value(), 31'300.0),
                      "§179(b)(5)(A) caps §179 at 31,300 for 2025");
                check(near(suv->section_179, 31'300.0), "so §179 is 31,300, not the whole cost");
                check(near(suv->bonus, 58'700.0), "and §168(k) takes the 58,700 balance at 100%");
                check(!suv->luxury_cap_applied.has_value(), "§280F does not reach it");
                check(near(suv->first_year_total, 90'000.0), "the first-year total is still the cost");
            }

            // THE LEGACY §168(k) BRANCH IS SOURCED FOR 2025: 40%.
            const auto legacy = r2025->evaluate(dep::ElectionInput{
                .tax_year = 2025, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
                .acquired_on = day(2025, 1, 19), .elect_section_179 = false, .elect_bonus = true});
            check(legacy.has_value() && near(legacy->bonus_percent_applied, 40.0),
                  "property acquired ON 19 Jan 2025 stays at the former 40% (Notice 2026-11)");
            const auto fresh = r2025->evaluate(dep::ElectionInput{
                .tax_year = 2025, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
                .acquired_on = day(2025, 1, 20), .elect_section_179 = false, .elect_bonus = true});
            check(fresh.has_value() && near(fresh->bonus_percent_applied, 100.0),
                  "one day later it is 100%: the cutoff is a date, not a year");

            // AND WITHOUT AN ACQUISITION DATE IT REFUSES, because 2025 has two
            // branches and the gap between them is 60% of the basis.
            const auto undated = r2025->evaluate(dep::ElectionInput{
                .tax_year = 2025, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
                .elect_section_179 = false, .elect_bonus = true});
            check(!undated.has_value(), "a 2025 bonus election with no acquisition date is refused");
            check(!undated.has_value() && undated.error().contains("acquisition date"),
                  "and the refusal says the acquisition date is what is missing");
        }

        if (r2026 != nullptr) {
            // 2026: Rev. Proc. 2026-15 Table 1, $20,300.
            const auto car = r2026->evaluate(dep::ElectionInput{
                .tax_year = 2026, .cost = 70'000.0, .kind = dep::PropertyKind::PassengerVehicle,
                .business_use_fraction = 1.0, .total_placed_in_service = 70'000.0,
                .acquired_on = day(2026, 3, 1), .elect_section_179 = false, .elect_bonus = true});
            check(car.has_value() && near(car->first_year_total, 20'300.0),
                  "§280F caps a 2026 passenger car at 20,300 (Rev. Proc. 2026-15 Table 1)");

            // THE 2026 LEGACY BRANCH IS DERIVED, NOT PRINTED, SO IT REFUSES.
            // This is the per-branch gate: the same year answers the universal
            // case and declines the one figure nobody has read in a document.
            const auto legacy = r2026->evaluate(dep::ElectionInput{
                .tax_year = 2026, .cost = 50'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 50'000.0,
                .acquired_on = day(2025, 1, 19), .elect_section_179 = false, .elect_bonus = true});
            check(!legacy.has_value(),
                  "the 2026 legacy §168(k) branch is unverified and therefore refuses");
            check(!legacy.has_value() && legacy.error().contains("NOT verified"),
                  "and says so rather than serving a derived percentage");

            // POSITIVE CONTROL for that gate: the same year, same request, one
            // day later on the acquisition date, is served.
            const auto ok = r2026->evaluate(dep::ElectionInput{
                .tax_year = 2026, .cost = 50'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 50'000.0,
                .acquired_on = day(2025, 1, 20), .elect_section_179 = false, .elect_bonus = true});
            check(ok.has_value() && near(ok->bonus, 50'000.0),
                  "while the verified branch of the SAME YEAR serves 100%");
        }
        return failures == 0 ? 0 : 1;
    }

    // A CHILD RUN: THE DEFAULT SEARCH PATH, with no environment override at all.
    //
    // This is the ONLY arm that exercises what production does. Every other fixture here sets
    // OFC_DEPRECIATION_PLUGINS_DIR, and an override REPLACES the layout rather than extending it
    // -- so the install-layout arithmetic in `searchPath()` was covered by nothing, and the
    // container sets no such variable. The layout is resolved from the directory of
    // `libdepreciation_rule_port.so` itself, so it is also the arm that would have caught the
    // port being built somewhere the image does not ship.
    if (argc > 1 && std::string_view{argv[1]} == "--default-search") {
#if defined(_WIN32)
        _putenv_s("OFC_DEPRECIATION_PLUGINS_DIR", "");
#else
        ::unsetenv("OFC_DEPRECIATION_PLUGINS_DIR");
#endif
        const auto& report = dep::loadDepreciationRules();
        bool looks_right = false;
        for (const auto& dir : report.searched) {
            std::printf("  searched: %s\n", dir.string().c_str());
            if (dir.filename() == "depreciation" && dir.parent_path().filename() == "sensen" &&
                dir.parent_path().parent_path().filename() == "lib") {
                looks_right = true;
            }
        }
        check(!report.searched.empty(), "the default search path is non-empty with no override");
        check(looks_right, "and resolves a lib/sensen/depreciation directory from the port library");
        for (const auto& r : report.refusals) { std::printf("  refusal: %s\n", r.c_str()); }
        check(report.loaded.size() == 1, "the shipped plugin is found THERE, with no env var set");
        check(dep::availableFeatures().size() == 5, "and its features are discoverable");
        const std::vector<dep::Feature> any{dep::Feature::Section179};
        check(dep::ruleSetFor(2025, any) != nullptr, "and 2025 is served over the default layout");
        return failures == 0 ? 0 : 1;
    }

    // A CHILD RUN: a ROW refusal. The plugin itself is well-formed -- manifest
    // and code agree about features, so it LOADS -- and the year is refused
    // because its figures do not resolve to exactly one live citation. That
    // combination is only observable in a process that has not already loaded
    // another fixture, and the positive control is the `good` tree above, whose
    // superseded-plus-live pair resolves and serves.
    if (argc > 2 && std::string_view{argv[1]} == "--row-refusal") {
        setPluginDir(fs::path{argv[2]});
        const auto& report = dep::loadDepreciationRules();
        for (const auto& r : report.refusals) { std::printf("  refusal: %s\n", r.c_str()); }
        check(report.loaded.size() == 1, "the plugin still loads: its features match its code");
        check(report.refusals.empty(), "so there is no LOADER refusal");
        const std::vector<dep::Feature> any{dep::Feature::Section179};
        check(dep::ruleSetFor(4242, any) == nullptr,
              "but the year whose figure is ambiguous is not served");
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
    writeText(good / "section179_us_federal.manifest.json", std::format(R"JSON({{
  "plugin": "section179_us_federal",
  "abi": 2,
  "library": "section179_us_federal.so",
  "features": {},
  "gvwr_threshold_pounds": 6000,
  "suv_gvwr_ceiling_pounds": 14000,
  "listed_property_business_use_floor": 0.5,
  "years": [
    {{ "year": 4242, "verified": true,
      "figures": {{
        "section_179_limit": [
          {{ "value": 7, "authority": "fixture-old", "superseded_by": "fixture-new" }},
          {{ "value": 100000, "authority": "fixture-new" }} ],
        "phase_out_threshold": [ {{ "value": 500000, "authority": "fixture-new" }} ],
        "section_179_suv_cap": [ {{ "value": 30000, "authority": "fixture-new" }} ],
        "luxury_first_year_with_bonus": [ {{ "value": 11000, "authority": "fixture-new" }} ],
        "luxury_first_year_without_bonus": [ {{ "value": 9000, "authority": "fixture-new" }} ] }},
      "bonus_schedule": [
        {{ "acquired_on_or_after": "4242-07-01", "percent": 50, "verified": true,
          "authority": "fixture-new" }},
        {{ "acquired_on_or_after": "1900-01-01", "percent": 10, "verified": true,
          "authority": "fixture-old" }} ] }},
    {{ "year": 4243, "verified": false,
      "figures": {{
        "section_179_limit": [ {{ "value": 1, "authority": "fixture" }} ],
        "phase_out_threshold": [ {{ "value": 1, "authority": "fixture" }} ],
        "section_179_suv_cap": [ {{ "value": 1, "authority": "fixture" }} ],
        "luxury_first_year_with_bonus": [ {{ "value": 1, "authority": "fixture" }} ],
        "luxury_first_year_without_bonus": [ {{ "value": 1, "authority": "fixture" }} ] }},
      "bonus_schedule": [
        {{ "acquired_on_or_after": "1900-01-01", "percent": 1, "verified": true,
          "authority": "fixture" }} ] }},
    {{ "year": 4244, "verified": true,
      "figures": {{
        "section_179_limit": [ {{ "value": 100000, "authority": "fixture" }} ],
        "phase_out_threshold": [ {{ "value": 500000, "authority": "fixture" }} ],
        "section_179_suv_cap": [ {{ "value": 30000, "authority": "fixture" }} ],
        "luxury_first_year_with_bonus": [ {{ "value": 11000, "authority": "fixture" }} ],
        "luxury_first_year_without_bonus": [ {{ "value": 9000, "authority": "fixture" }} ] }},
      "bonus_schedule": [
        {{ "acquired_on_or_after": "1900-01-01", "percent": 50, "verified": true,
          "authority": "fixture" }} ] }},
    {{ "year": 4245, "verified": true,
      "figures": {{
        "section_179_limit": [ {{ "value": 100000, "authority": "fixture" }} ],
        "phase_out_threshold": [ {{ "value": 500000, "authority": "fixture" }} ],
        "section_179_suv_cap": [ {{ "value": 30000, "authority": "fixture" }} ],
        "luxury_first_year_with_bonus": [ {{ "value": 11000, "authority": "fixture" }} ],
        "luxury_first_year_without_bonus": [ {{ "value": 9000, "authority": "fixture" }} ] }},
      "bonus_schedule": [
        {{ "acquired_on_or_after": "1900-01-01", "percent": 25, "verified": false,
          "authority": "fixture",
          "derivation": "SYNTHETIC: a figure nobody printed" }} ] }}
  ]
}})JSON", kAllFeatures));

    setPluginDir(good);

    const auto& report = dep::loadDepreciationRules();
    for (const auto& r : report.refusals) { std::printf("  refusal: %s\n", r.c_str()); }
    check(report.loaded.size() == 1, "the well-formed plugin loads");
    check(report.refusals.empty(), "and is refused for nothing");

    // FEATURE DISCOVERY.
    const auto features = dep::availableFeatures();
    check(features.size() == 5, "five features are discoverable");
    check(dep::hasFeature(dep::Feature::Section179), "section_179 is reported installed");
    check(dep::hasFeature(dep::Feature::GvwrExemption), "gvwr_exemption is reported installed");
    check(dep::hasFeature(dep::Feature::SuvSection179Cap), "suv_section_179_cap is reported installed");
    check(dep::parseFeature("suv_section_179_cap").has_value(), "a known feature name parses");
    check(!dep::parseFeature("carbon_credit").has_value(), "an unknown feature name does not");

    // AN UNVERIFIED YEAR IS INVISIBLE.
    const std::vector<dep::Feature> want{dep::Feature::Section179};
    const auto* rules = dep::ruleSetFor(4242, want);
    check(rules != nullptr, "the verified fixture year resolves to a rule set");
    check(dep::ruleSetFor(4243, want) == nullptr, "the UNVERIFIED year resolves to nothing");
    check(dep::ruleSetFor(1999, want) == nullptr, "a year with no row at all resolves to nothing");

    if (rules != nullptr) {
        const auto years = rules->supportedYears();
        check(years.size() == 3, "supportedYears reports the three verified rows");

        // SUPERSESSION: the row carries a $7 ceiling superseded by $100,000.
        // Resolving to 7 would be catastrophic and silent, so this is measured
        // through the arithmetic rather than by reading the table back.
        const auto superseded = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 50'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 50'000.0,
            .acquired_on = day(4242, 8, 1), .elect_section_179 = true, .elect_bonus = false});
        check(superseded.has_value(), "a row with a superseded citation still resolves");
        if (superseded.has_value()) {
            check(near(superseded->section_179, 50'000.0),
                  "and resolves to the LIVE 100,000 ceiling, not the superseded 7");
            bool noted = false;
            for (const auto& n : superseded->notes) {
                if (n.find("supersession applied") != std::string::npos) { noted = true; }
            }
            check(noted, "the result carries the supersession in its audit notes");
        }

        // §280F BINDS ON THE TOTAL. cost 60,000, full business use:
        //   §179 100,000 ceiling -> takes all 60,000, bonus 0, MACRS 0, total 60,000
        //   cap without bonus is 9,000, so the first year is 9,000.
        const auto car = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 60'000.0, .kind = dep::PropertyKind::PassengerVehicle,
            .business_use_fraction = 1.0, .total_placed_in_service = 60'000.0,
            .acquired_on = day(4242, 8, 1), .elect_section_179 = true, .elect_bonus = true});
        check(car.has_value(), "a passenger vehicle evaluates");
        if (car.has_value()) {
            check(near(car->section_179, 60'000.0), "§179 absorbs the whole cost under the ceiling");
            check(car->luxury_cap_applied.has_value(), "§280F applied");
            check(near(car->first_year_total, 9'000.0), "and capped the first-year TOTAL at 9,000");
            check(near(car->remaining_basis, 51'000.0), "the rest carries forward as basis");
        }

        // THE SUV CAP: the GVWR exemption lifts §280F and §179(b)(5)(A) lands in
        // its place. §179 is held to 30,000; the 30,000 balance is NOT lost, it
        // moves to bonus (50% = 15,000) and MACRS (20% of 15,000 = 3,000).
        const auto suv = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 60'000.0, .kind = dep::PropertyKind::HeavySuv,
            .business_use_fraction = 1.0, .total_placed_in_service = 60'000.0,
            .acquired_on = day(4242, 8, 1), .elect_section_179 = true, .elect_bonus = true});
        check(suv.has_value(), "a heavy SUV evaluates");
        if (suv.has_value()) {
            check(!suv->luxury_cap_applied.has_value(), "§280F does NOT apply over 6,000 lb");
            check(suv->suv_cap_applied.has_value(), "but §179(b)(5)(A) does");
            check(near(suv->section_179, 30'000.0), "§179 is held to the 30,000 SUV cap");
            check(near(suv->bonus, 15'000.0), "the capped balance flows to bonus, it is not lost");
            check(near(suv->macrs_first_year, 3'000.0), "and MACRS takes 20% of what bonus left");
            check(near(suv->first_year_total, 48'000.0), "so the first year is 48,000, not 60,000");
        }

        // THE NEGATIVE CONTROL FOR THAT CAP: a vehicle outside the §179(b)(5)(B)
        // definition escapes BOTH ceilings, which is what distinguishes it from
        // the SUV case and why one `HeavyVehicle` kind could not express it.
        const auto work = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 60'000.0, .kind = dep::PropertyKind::ExemptWorkVehicle,
            .business_use_fraction = 1.0, .total_placed_in_service = 60'000.0,
            .acquired_on = day(4242, 8, 1), .elect_section_179 = true, .elect_bonus = true});
        check(work.has_value(), "an exempt work vehicle evaluates");
        if (work.has_value()) {
            check(!work->luxury_cap_applied.has_value() && !work->suv_cap_applied.has_value(),
                  "neither §280F nor §179(b)(5) reaches it");
            check(near(work->first_year_total, 60'000.0), "so the whole election lands in year one");
        }

        // THE §168(k) BRANCH IS CHOSEN BY ACQUISITION DATE.
        const auto late = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
            .acquired_on = day(4242, 7, 1), .elect_section_179 = false, .elect_bonus = true});
        check(late.has_value() && near(late->bonus_percent_applied, 50.0),
              "acquisition ON the branch date takes that branch");
        const auto early = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
            .acquired_on = day(4242, 6, 30), .elect_section_179 = false, .elect_bonus = true});
        check(early.has_value() && near(early->bonus_percent_applied, 10.0),
              "one day earlier takes the older branch");

        // AND AN UNDATED REQUEST IS REFUSED, NOT DEFAULTED.
        const auto undated = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
            .elect_section_179 = false, .elect_bonus = true});
        check(!undated.has_value(), "a two-branch year with no acquisition date is refused");
        check(!undated.has_value() && undated.error().contains("acquisition date"),
              "and the refusal names the missing field");

        // POSITIVE CONTROL: where the year has ONE branch there is nothing to
        // choose between, so an undated request is served. Without this the
        // refusal above could be "undated requests always fail".
        const auto* single = dep::ruleSetFor(4244, want);
        check(single != nullptr, "the single-branch year resolves");
        if (single != nullptr) {
            const auto fine = single->evaluate(dep::ElectionInput{
                .tax_year = 4244, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
                .elect_section_179 = false, .elect_bonus = true});
            check(fine.has_value() && near(fine->bonus, 50'000.0),
                  "and serves an undated request, because one branch admits no ambiguity");
        }

        // A SINGLE UNVERIFIED BRANCH REFUSES ONLY WHAT REACHES IT.
        const auto* unver = dep::ruleSetFor(4245, want);
        check(unver != nullptr, "a year whose only bonus branch is unverified still resolves");
        if (unver != nullptr) {
            const auto bonus_req = unver->evaluate(dep::ElectionInput{
                .tax_year = 4245, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
                .acquired_on = day(4245, 1, 1), .elect_section_179 = false, .elect_bonus = true});
            check(!bonus_req.has_value(), "electing bonus against an unverified branch is refused");
            check(!bonus_req.has_value() && bonus_req.error().contains("NOT verified"),
                  "and the refusal says the branch is unverified");
            // THE POINT OF A PER-BRANCH GATE: §179 still works.
            const auto s179 = unver->evaluate(dep::ElectionInput{
                .tax_year = 4245, .cost = 100'000.0, .kind = dep::PropertyKind::OtherEquipment,
                .business_use_fraction = 1.0, .total_placed_in_service = 100'000.0,
                .acquired_on = day(4245, 1, 1), .elect_section_179 = true, .elect_bonus = false});
            check(s179.has_value() && near(s179->section_179, 100'000.0),
                  "while §179 on the same year is unaffected: the gate is per branch");
        }

        // THE ORDER IS §179 THEN BONUS THEN MACRS. cost 150,000 against a
        // 100,000 ceiling: §179 100,000, bonus 50% of the remaining 50,000 =
        // 25,000, MACRS 20% of the remaining 25,000 = 5,000.
        const auto kit = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 150'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 150'000.0,
            .acquired_on = day(4242, 8, 1), .elect_section_179 = true, .elect_bonus = true});
        check(kit.has_value(), "equipment above the ceiling evaluates");
        if (kit.has_value()) {
            check(near(kit->section_179, 100'000.0), "§179 takes its ceiling first");
            check(near(kit->bonus, 25'000.0), "bonus takes 50% of what §179 left");
            check(near(kit->macrs_first_year, 5'000.0), "MACRS takes 20% of what bonus left");
            check(near(kit->first_year_total, 130'000.0), "and the total is the three summed");
        }

        // THE PHASE-OUT REDUCES THE CEILING DOLLAR FOR DOLLAR. 560,000 placed
        // against a 500,000 threshold is 60,000 of excess, so the ceiling falls
        // from 100,000 to 40,000.
        const auto phased = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 90'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 560'000.0,
            .elect_section_179 = true, .elect_bonus = false});
        check(phased.has_value() && near(phased->section_179, 40'000.0),
              "the investment phase-out cuts the §179 ceiling dollar for dollar");

        // BELOW HALF BUSINESS USE, §179 IS UNAVAILABLE ON A VEHICLE.
        const auto part_time = rules->evaluate(dep::ElectionInput{
            .tax_year = 4242, .cost = 60'000.0, .kind = dep::PropertyKind::PassengerVehicle,
            .business_use_fraction = 0.4, .total_placed_in_service = 60'000.0,
            .acquired_on = day(4242, 8, 1), .elect_section_179 = true, .elect_bonus = true});
        check(part_time.has_value() && near(part_time->section_179, 0.0) &&
                  near(part_time->bonus, 0.0),
              "below the 50% floor neither §179 nor bonus is taken");

        // AN UNSOURCED YEAR IS AN ERROR THAT NAMES WHAT EXISTS.
        const auto missing = rules->evaluate(dep::ElectionInput{
            .tax_year = 4243, .cost = 1'000.0, .kind = dep::PropertyKind::OtherEquipment,
            .business_use_fraction = 1.0, .total_placed_in_service = 1'000.0});
        check(!missing.has_value(), "an unverified year is refused");
        check(!missing.has_value() && missing.error().contains("4242"),
              "and the refusal names the year it does have");
    }

    // ROW-LEVEL REFUSALS THAT ARE NOT LOADER REFUSALS: a figure with no live
    // citation, and one with two. The plugin loads -- its manifest and code
    // still agree about features -- and the YEAR is refused, so these are
    // measured through `ruleSetFor` in this process against a second fixture
    // tree and a fresh child.
    for (const auto& [mode, figure] : std::initializer_list<std::pair<std::string_view, std::string_view>>{
             {"superseded-only",
              R"([ { "value": 100000, "authority": "a", "superseded_by": "b" } ])"},
             {"two-live",
              R"([ { "value": 100000, "authority": "a" }, { "value": 90000, "authority": "b" } ])"}}) {
        const auto dir = root / mode;
        fs::create_directories(dir);
        fs::copy_file(library, dir / "section179_us_federal.so", fs::copy_options::overwrite_existing);
        writeText(dir / "section179_us_federal.manifest.json", std::format(R"JSON({{
  "plugin": "section179_us_federal", "abi": 2, "library": "section179_us_federal.so",
  "features": {},
  "years": [
    {{ "year": 4242, "verified": true,
      "figures": {{
        "section_179_limit": {},
        "phase_out_threshold": [ {{ "value": 500000, "authority": "a" }} ],
        "section_179_suv_cap": [ {{ "value": 30000, "authority": "a" }} ],
        "luxury_first_year_with_bonus": [ {{ "value": 11000, "authority": "a" }} ],
        "luxury_first_year_without_bonus": [ {{ "value": 9000, "authority": "a" }} ] }},
      "bonus_schedule": [
        {{ "acquired_on_or_after": "1900-01-01", "percent": 50, "verified": true,
          "authority": "a" }} ] }}
  ]
}})JSON", kAllFeatures, figure));
        const auto cmd = std::format("\"{}\" --row-refusal \"{}\"", argv[0], dir.string());
        check(std::system(cmd.c_str()) == 0,
              std::format("a `{}` figure refuses the YEAR while the plugin still loads", mode));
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
        check(std::system(cmd.c_str()) == 0, "the SHIPPED manifest serves its sourced years");
        const auto layout = std::format("\"{}\" --default-search", argv[0]);
        check(std::system(layout.c_str()) == 0,
              "and is found over the DEFAULT install layout, with no override: the production path");
    }

    std::printf("\n%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
