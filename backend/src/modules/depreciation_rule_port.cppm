/**
 * The dependency-injection seam for ACCELERATED depreciation elections, and the
 * feature discovery that tells a caller which ones are actually installed.
 *
 * @author Olumuyiwa Oluwasanmi
 *
 * WHY A PLUGIN AND NOT A FUNCTION IN `tax_deduction.cppm`. Section 179 and bonus
 * depreciation are not one more formula beside SLN, SYD, DDB and MACRS. Those
 * four are arithmetic over a cost and a life, they are the same in every
 * jurisdiction and every year, and `ComputeDepreciation` has served them from a
 * single switch since it was written. An ELECTION is a different kind of thing:
 *
 *   1. IT IS STATUTORY AND IT MOVES ANNUALLY. The dollar ceiling, the
 *      investment phase-out threshold and the §280F passenger-vehicle caps are
 *      set per tax year by Congress and by IRS revenue procedures. A figure
 *      extrapolated from last year is confidently wrong in the direction a user
 *      would act on -- the standard `tax_deduction.cppm` already holds, where an
 *      unknown year is REFUSED rather than guessed.
 *   2. IT IS NOT ALWAYS PRESENT. The engine must serve a caller that has no
 *      election rules installed at all, and it must say so rather than return a
 *      zero that is indistinguishable from "no deduction available".
 *   3. ITS RULES ARE A PROJECT, NOT A PARAMETER. The GVWR 6,000 lb exemption,
 *      the ordering of §179 before bonus before MACRS, the business-use
 *      proportion and the recapture on a use drop are each their own body of
 *      rules. Compiling all of that into the engine makes every consumer of
 *      `ComputeDepreciation` carry a tax code it never calls.
 *
 * So the rules load as shared objects under `lib/sensen/depreciation`, discovered at run time,
 * and this module is the only thing the engine links. It is the same shape
 * sensen uses for its foreign-predicate plugins -- an ABI constant, a build-id
 * handshake, a register entry point and a registrar the plugin calls -- because
 * a second plugin mechanism in one process is a second set of ways to fail.
 *
 * FEATURE DISCOVERY IS THE POINT, not a convenience. `availableFeatures()`
 * answers "what can this build actually compute" WITHOUT computing anything, so
 * a service can advertise `section_179` to one caller and withhold it from
 * another by install layout alone, and a page can hide an input it has no rules
 * behind. A plugin declares its features in its manifest AND re-declares them
 * through the registrar; `loadDepreciationRules` refuses a plugin whose two
 * declarations disagree, because a manifest that lies is worse than no manifest.
 *
 * WHAT THIS IS NOT. It is not tax advice, it is not a return, and an installed
 * plugin is not a promise that an election is available to a particular
 * taxpayer: §179 is limited by business income, bonus interacts with state
 * conformity, and neither is modelled here. Those are stated rather than
 * discovered, because a number that looks like a tax calculation invites being
 * used as one.
 */
module;

#include <new>

export module depreciation_rule_port;

import std;

export namespace mortgage_calculator::depreciation {

/* ----------------------------------------------------------------- the ABI */

/// Bumped when anything below changes shape. A plugin built against a different
/// value is refused by the handshake rather than called.
inline constexpr std::uint32_t kDepreciationRulePortAbi = 2U;

inline constexpr std::string_view kAbiSymbol = "ofc_depreciation_rule_abi";
inline constexpr std::string_view kBuildIdSymbol = "ofc_depreciation_rule_build_id";
inline constexpr std::string_view kRegisterSymbol = "ofc_depreciation_rule_register";

/// The plugin family directory under `<prefix>/lib/sensen/`.
inline constexpr std::string_view kFamily = "depreciation";

/// Overrides the discovered search path entirely, for tests and for an operator
/// who installs rules outside the layout.
inline constexpr std::string_view kPluginDirEnv = "OFC_DEPRECIATION_PLUGINS_DIR";

/// Identifies THIS build of the port. A plugin compiled against a different
/// build of these declarations is refused: the structs below cross the boundary
/// by value, so a layout change that the ABI number did not catch would be read
/// as garbage rather than rejected.
[[nodiscard]] auto buildId() noexcept -> std::uint64_t;

/// The same value as text, for logs and for the handshake's error detail.
[[nodiscard]] auto buildIdText() noexcept -> std::string_view;

/* ------------------------------------------------------------- the features */

/// What a plugin can compute. A caller asks for these BY NAME, so a rule set
/// that implements one and not the other advertises only what it has.
enum class Feature : std::uint8_t {
    Section179,       ///< IRC §179 expensing election
    BonusDepreciation,///< IRC §168(k) additional first-year depreciation
    LuxuryAutoCap,    ///< IRC §280F passenger-vehicle ceilings
    GvwrExemption,    ///< the over-6,000 lb exclusion from §280F
    /// IRC §179(b)(5)(A): the separate dollar cap on a sport utility vehicle.
    /// IT IS NOT THE SAME BRANCH AS `GvwrExemption` AND NOT ITS COMPLEMENT.
    /// §179(b)(5)(B)(i)(II) defines an SUV as a vehicle NOT subject to §280F
    /// and rated at not more than 14,000 lb, so the vehicles the GVWR
    /// exemption rescues from §280F are exactly the ones this cap then binds.
    /// A rule set offering the exemption without this cap lets a $90,000 SUV
    /// expense in full, which overstates the first year by tens of thousands.
    SuvSection179Cap,
};

[[nodiscard]] auto to_string(Feature f) noexcept -> std::string_view;

/// `std::nullopt` when the name is not a feature this port knows -- which is how
/// a manifest naming a feature from a NEWER port is refused rather than ignored.
[[nodiscard]] auto parseFeature(std::string_view name) noexcept -> std::optional<Feature>;

/* -------------------------------------------------------------- the request */

/// THE STATUTE DRAWS THREE VEHICLE LINES, NOT TWO, and the middle one is the
/// one a calculator usually gets wrong. §280F reaches a passenger automobile;
/// over 6,000 lb GVWR escapes it; but §179(b)(5) then imposes its own cap on
/// whatever escaped, unless the vehicle is also outside the SUV definition by
/// §179(b)(5)(B)(ii) -- a cargo bed of at least six feet, seating for more than
/// nine behind the driver, or a fully enclosed driver compartment -- or is rated
/// over 14,000 lb. Collapsing the middle two into one "heavy vehicle" is what
/// makes a heavy SUV look fully expensable.
enum class PropertyKind : std::uint8_t {
    PassengerVehicle,   ///< §280F applies: at or under 6,000 lb GVWR
    HeavySuv,           ///< over 6,000 lb GVWR: no §280F, but §179(b)(5) caps §179
    ExemptWorkVehicle,  ///< outside §179(b)(5)(B) too: neither ceiling applies
    OtherEquipment,     ///< §179 property that is not a vehicle
};

struct ElectionInput {
    /// REQUIRED. Every ceiling below is set per tax year; see the module comment.
    int tax_year{0};
    double cost{0.0};
    PropertyKind kind{PropertyKind::PassengerVehicle};
    /// Fraction in (0, 1]. Below 50% §179 is unavailable on listed property.
    double business_use_fraction{1.0};
    /// Total §179 property placed in service this year, which drives the
    /// investment phase-out. Equal to `cost` when this is the only asset.
    double total_placed_in_service{0.0};
    /// WHEN THE PROPERTY WAS ACQUIRED, which is what the §168(k) percentage
    /// turns on -- NOT the placed-in-service year. OBBBA § 70301(c)(1) applies
    /// the permanent 100% allowance to property "acquired after January 19,
    /// 2025", and § 70301(c)(4) fixes the acquisition date at the earlier of
    /// the acquisition and any written binding contract for it, so two
    /// identical trucks placed in service the same week can carry different
    /// percentages. A rule set whose year row offers more than one branch MUST
    /// refuse when this is absent rather than pick one: the difference between
    /// 100% and 40% of a $60,000 basis is $36,000, and a default here would
    /// silently choose which.
    std::optional<std::chrono::year_month_day> acquired_on{};
    /// Which elections the taxpayer is making. A plugin may serve a subset.
    bool elect_section_179{true};
    bool elect_bonus{true};
};

struct ElectionResult {
    double section_179{0.0};
    double bonus{0.0};
    /// The first-year MACRS charge on what neither election absorbed.
    double macrs_first_year{0.0};
    /// section_179 + bonus + macrs_first_year, after any §280F ceiling.
    double first_year_total{0.0};
    /// The §280F ceiling that bound, when one did. Absent when none applied.
    std::optional<double> luxury_cap_applied{};
    /// Set when §179(b)(5)(A) bound the §179 amount, to the cap applied.
    std::optional<double> suv_cap_applied{};
    /// The §168(k) percentage actually used, so a caller can show WHICH branch
    /// of the acquisition-date rule its answer came from.
    double bonus_percent_applied{0.0};
    /// Basis carried into later years.
    double remaining_basis{0.0};
    /// Plain-language notes a page may print, e.g. which limit bound and why.
    std::vector<std::string> notes{};
};

/* --------------------------------------------------------------- the plugin */

/// One installed rule set. Implemented in the plugin, called by the engine.
class RuleSet {
public:
    RuleSet() = default;
    virtual ~RuleSet() = default;
    RuleSet(const RuleSet&) = delete;
    auto operator=(const RuleSet&) -> RuleSet& = delete;
    RuleSet(RuleSet&&) = delete;
    auto operator=(RuleSet&&) -> RuleSet& = delete;

    /// Stable identifier, e.g. "section179_us_federal".
    [[nodiscard]] virtual auto name() const -> std::string_view = 0;

    /// What this rule set computes. MUST equal its manifest's `features`.
    [[nodiscard]] virtual auto features() const -> std::vector<Feature> = 0;

    /// Tax years this rule set has SOURCED figures for. An unknown year is
    /// refused by `evaluate` rather than extrapolated.
    [[nodiscard]] virtual auto supportedYears() const -> std::vector<int> = 0;

    /// The election, or a refusal naming what is missing or out of range.
    [[nodiscard]] virtual auto evaluate(const ElectionInput& in) const
        -> std::expected<ElectionResult, std::string> = 0;
};

/// What a plugin is handed to publish its rule sets.
class Registrar {
public:
    Registrar() = default;
    virtual ~Registrar() = default;
    Registrar(const Registrar&) = delete;
    auto operator=(const Registrar&) -> Registrar& = delete;
    Registrar(Registrar&&) = delete;
    auto operator=(Registrar&&) -> Registrar& = delete;

    /// Ownership passes to the host. A null or unnamed rule set is refused.
    virtual void add(std::unique_ptr<RuleSet> rules) = 0;

    /// The plugin's own manifest, so a rule set can read its year table FROM
    /// DATA rather than carry statutory constants compiled in.
    ///
    /// That is the whole reason this exists. Every ceiling §179 and §280F
    /// impose is set per tax year by statute and revenue procedure, so a year
    /// added to the table is a SOURCING decision, not a code change -- and a
    /// constant in a .cpp cannot carry the citation that makes it checkable.
    /// `tax_deduction.cppm` already holds this standard for the mortgage
    /// interest tables; this keeps the elections to it.
    [[nodiscard]] virtual auto manifestPath() const -> const std::filesystem::path& = 0;
};

/// The three symbols a plugin exports, ALL AS FUNCTIONS.
///
/// `kAbiSymbol` and `kBuildIdSymbol` are called, not read: the handshake
/// resolves each symbol and invokes it. Exporting them as data objects of the
/// right type links and loads and then segfaults when the loader jumps into the
/// object, which is a crash whose stack blames the validator. A plugin
/// therefore defines:
///     extern "C" auto ofc_depreciation_rule_abi() noexcept -> std::uint32_t;
///     extern "C" auto ofc_depreciation_rule_build_id() noexcept -> std::uint64_t;
///     extern "C" void ofc_depreciation_rule_register(Registrar&);
/// each marked `__attribute__((visibility("default")))`, because the build
/// helper hides everything else by default.
using AbiEntry = std::uint32_t (*)() noexcept;
using BuildIdEntry = std::uint64_t (*)() noexcept;
using RegisterEntry = void (*)(Registrar&);

/* ----------------------------------------------------------------- the host */

struct LoadedPlugin {
    std::filesystem::path file;
    std::string plugin;          ///< manifest `plugin` name
    std::vector<std::string> rule_sets;
    std::vector<Feature> features;
};

struct LoadReport {
    std::vector<LoadedPlugin> loaded;
    /// One entry per plugin that was found and REFUSED, with the reason. A
    /// refusal is reported rather than logged-and-dropped: a rule set silently
    /// absent reads downstream as "this taxpayer gets no deduction".
    std::vector<std::string> refusals;
    std::vector<std::filesystem::path> searched;
};

/// Discover, handshake and load every rule plugin in the search path.
///
/// Idempotent: the first call loads, later calls return the same report. Thread
/// safe. A plugin whose manifest and registrar disagree about features is
/// refused, as is one whose ABI or build id does not match this port.
[[nodiscard]] auto loadDepreciationRules() -> const LoadReport&;

/// FEATURE DISCOVERY. The union of every loaded rule set's features, sorted and
/// unique. Empty means no rules are installed, which is a legitimate state and
/// the reason this returns a set rather than throwing.
[[nodiscard]] auto availableFeatures() -> std::vector<Feature>;

/// Whether `f` is installed. The cheap question a service answers per request.
[[nodiscard]] auto hasFeature(Feature f) -> bool;

/// The rule set covering `tax_year` and offering every feature in `required`,
/// or nothing. Chosen by name order so two installed plugins resolve stably.
[[nodiscard]] auto ruleSetFor(int tax_year, std::span<const Feature> required) -> const RuleSet*;

}  // namespace mortgage_calculator::depreciation
