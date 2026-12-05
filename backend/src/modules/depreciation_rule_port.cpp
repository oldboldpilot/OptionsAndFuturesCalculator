/**
 * Bodies for `depreciation_rule_port`: discovery, handshake, manifest, registry.
 *
 * @author Olumuyiwa Oluwasanmi
 *
 * The shape is deliberately `logic_foreign_port.cpp`'s, down to the refusal log:
 * one plugin mechanism in this process, not two. What differs is the subject --
 * rule sets rather than predicates -- and the CROSS-CHECK, which that loader has
 * no need of: a depreciation manifest declares `features`, the registered rule
 * set declares them again in code, and a disagreement refuses the plugin. A
 * manifest is what `availableFeatures()` would otherwise be trusted to report
 * without anything having verified it, and a feature advertised but not
 * implemented is worse than one absent: the caller stops asking the question it
 * would have asked.
 */
module;

#include <algorithm>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

module depreciation_rule_port;

import std;

import fastjson;
import sensen.plugin_loader_support;
import sensen.shared_library;

// WHY THE INSTALL LAYOUT IS RESOLVED LOCALLY AND NOT IMPORTED.
// `sensen.plugin_install_layout` and `sensen.plugin_file` already express exactly
// `installDirectories` and `canonicalKey` below, and importing them would be the
// right thing -- except that NEITHER IS IN ANY SLIM GROUP. `SensenSlim.cmake`
// lists `plugin_loader_support` and `shared_library` under LOGIC and stops
// there, so `GROUPS ALL` does not compile those two and a consumer importing
// them links a module that was never built. That is the exact defect the project
// guide records twice: `logic_foreign_callback_port.cppm` was listed in no group
// and every slim consumer taking LOGIC broke, and sensen's own
// BUILD_SERVER_ONLY list omitted a module `sensen_serve` imports and killed a
// production configure 2391 ms into CMake.
//
// Adding them to a group is a SUBMODULE commit plus a pin bump plus both arms of
// `scripts/sensen_module_closure.py --check`, and the guide records that bumping
// the pin found a RED tip the last two times. That does not belong inside a
// tax-rule change. So the forty lines are duplicated here, deliberately and
// once, with this note: when those modules are grouped, delete
// `installDirectories` and `canonicalKey` and import them instead. The
// convention they implement -- `<prefix>/lib/sensen/<family>` -- is honoured
// exactly, so the layout is shared even while the code is not.

namespace fs = std::filesystem;

namespace mortgage_calculator::depreciation {

namespace {

/// This translation unit's own text, hashed. Any edit to the declarations that
/// cross the boundary changes it, so a plugin built against an older copy is
/// refused by the handshake even when the ABI number was not bumped.
constexpr std::string_view kBuildStamp = __FILE__ " " __DATE__ " " __TIME__;

[[nodiscard]] auto readFileText(const fs::path& file) -> std::optional<std::string> {
    std::ifstream in{file, std::ios::binary};
    if (!in) { return std::nullopt; }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (!in && !in.eof()) { return std::nullopt; }
    return buffer.str();
}

/// `<module_dir>/../lib/sensen/<family>`, the one layout every sensen plugin
/// host uses. Lexically normal and de-duplicated, like the module it mirrors.
[[nodiscard]] auto installDirectories(const fs::path& module_dir, std::string_view family)
    -> std::vector<fs::path> {
    std::vector<fs::path> out;
    const auto add = [&out](fs::path p) {
        p = p.lexically_normal();
        if (std::ranges::find(out, p) == out.end()) { out.push_back(std::move(p)); }
    };
    add(module_dir / ".." / "lib" / "sensen" / family);
    // A build tree puts the binary at `<build>/` and the plugins at
    // `<build>/lib/sensen/<family>`, with no `..` between them.
    add(module_dir / "lib" / "sensen" / family);
    return out;
}

/// Weakly canonical path as a de-duplication key, so the same manifest reached
/// through two search entries is loaded once.
[[nodiscard]] auto canonicalKey(const fs::path& file) -> std::string {
    std::error_code ec;
    const auto c = fs::weakly_canonical(file, ec);
    return ec ? file.string() : c.string();
}

[[nodiscard]] auto sortedUnique(std::vector<Feature> v) -> std::vector<Feature> {
    std::ranges::sort(v);
    const auto dup = std::ranges::unique(v);
    v.erase(dup.begin(), dup.end());
    return v;
}

/// The directories to look in, in order: the env override alone when set,
/// otherwise the install layout relative to this module.
[[nodiscard]] auto searchPath() -> std::vector<fs::path> {
    if (const auto raw = sensen::dl::envIfNonEmpty(kPluginDirEnv); raw.has_value()) {
        // AN OVERRIDE REPLACES THE LAYOUT RATHER THAN EXTENDING IT. A test that
        // points at a fixture directory must not also pick up whatever the
        // machine happens to have installed, or it passes for the wrong reason.
        return sensen::dl::splitSearchPath(raw.value());
    }
    const auto here = sensen::dl::currentModuleDirectory(
        reinterpret_cast<const void*>(&buildId));
    if (!here.has_value()) { return {}; }
    return installDirectories(here.value(), kFamily);
}

struct HostRegistrar final : Registrar {
    std::vector<std::unique_ptr<RuleSet>> collected{};
    std::vector<std::string> problems{};
    fs::path manifest{};

    [[nodiscard]] auto manifestPath() const -> const fs::path& override { return manifest; }

    void add(std::unique_ptr<RuleSet> rules) override {
        if (!rules) {
            problems.emplace_back("registered a null rule set");
            return;
        }
        if (rules->name().empty()) {
            problems.emplace_back("registered an unnamed rule set");
            return;
        }
        collected.push_back(std::move(rules));
    }
};

struct Registry {
    std::mutex mu{};
    bool loaded{false};
    LoadReport report{};
    /// Libraries stay mapped for the life of the process: a rule set's vtable
    /// lives in the plugin, so unloading it while a pointer is held is a crash
    /// with a stack that names this file and not the cause.
    std::vector<std::shared_ptr<sensen::dl::SharedLibrary>> libraries{};
    std::vector<std::unique_ptr<RuleSet>> rule_sets{};
};

[[nodiscard]] auto registry() -> Registry& {
    static Registry r{};
    return r;
}

/// The manifest's `features`, or a refusal naming what is wrong with it.
[[nodiscard]] auto manifestFeatures(const fastjson::json_value& obj, const fs::path& file,
                                    std::vector<std::string>& refusals)
    -> std::optional<std::vector<Feature>> {
    const auto& o = obj.as_object();
    const auto it = o.find("features");
    if (it == o.end() || !it->second.is_array()) {
        refusals.push_back(std::format("{}: manifest declares no `features` array", file.filename().string()));
        return std::nullopt;
    }
    std::vector<Feature> out;
    for (const auto& entry : it->second.as_array()) {
        if (!entry.is_string()) {
            refusals.push_back(std::format("{}: non-string entry in `features` (refused)", file.filename().string()));
            return std::nullopt;
        }
        const auto parsed = parseFeature(entry.as_string());
        if (!parsed.has_value()) {
            // A NAME THIS PORT DOES NOT KNOW IS A REFUSAL, NOT A SKIP. It means
            // the plugin was built against a newer port than this engine, and
            // loading the features it shares would advertise a partial rule set
            // as a whole one.
            refusals.push_back(std::format("{}: manifest names unknown feature '{}' (refused)",
                                           file.filename().string(), entry.as_string()));
            return std::nullopt;
        }
        out.push_back(parsed.value());
    }
    if (out.empty()) {
        refusals.push_back(std::format("{}: manifest `features` is empty", file.filename().string()));
        return std::nullopt;
    }
    return sortedUnique(std::move(out));
}

/**
 * A loader message with the plugin directory taken out of it.
 *
 * `SharedLibrary::open` documents its error as "the loader's own message
 * (dlerror, or the Windows error code)", and glibc's dlerror BEGINS WITH THE
 * PATH dlopen was handed:
 *
 *     /some/install/dir/libx.so: cannot open shared object file: No such file
 *
 * That text is interpolated into a refusal, and refusals are published by
 * GetDepreciationCapabilities on an ungated surface, so printing only the
 * basename of the file is not enough on its own -- the directory arrives inside
 * the message instead. The reason is the useful half and is kept verbatim.
 */
[[nodiscard]] auto withoutDirectory(std::string text, const fs::path& file) -> std::string {
    auto dir = file.parent_path().string();
    if (!dir.empty()) {
        dir.push_back('/');
        for (auto at = text.find(dir); at != std::string::npos; at = text.find(dir, at)) {
            text.erase(at, dir.size());
        }
    }
    // Removing the directory leaves dlerror's own "<file>: " in front of the
    // reason, and the caller prefixes the same name again -- "libx.so: libx.so:
    // cannot open shared object file". The reason is what the second half adds,
    // so a leading repeat of the file's own name is dropped.
    const auto repeated = file.filename().string() + ": ";
    if (text.starts_with(repeated)) { text.erase(0, repeated.size()); }
    return text;
}

void loadOne(const fs::path& manifest_file, Registry& reg) {
    auto& refusals = reg.report.refusals;

    // A REFUSAL IS PUBLISHED, SO IT CARRIES THE FILE NAME AND NEVER THE PATH.
    // `report.refusals` is returned verbatim by GetDepreciationCapabilities, and
    // the Finance surface is deliberately ungated (see "Security posture" in
    // docs/ENGINEERING_NOTES.md), so every string here reaches any caller that
    // asks. The other eight refusal sites in this file already use
    // `file.filename()`; these two used `manifest_file.string()`, which is the
    // ABSOLUTE path, so a manifest that merely failed to parse would have told
    // the world the container's plugin directory layout. The basename is all a
    // reader needs to find the offending file, and the full path is in the
    // server's own log where it belongs.
    const auto name = manifest_file.filename().string();

    const auto text = readFileText(manifest_file);
    if (!text.has_value()) {
        refusals.push_back(std::format("{}: unreadable manifest", name));
        return;
    }
    auto parsed = fastjson::parse(text.value());
    if (!parsed.has_value() || !parsed.value().is_object()) {
        refusals.push_back(std::format("{}: invalid JSON manifest", name));
        return;
    }
    const auto& obj = parsed.value().as_object();

    std::string plugin_name = manifest_file.stem().string();
    if (const auto it = obj.find("plugin"); it != obj.end() && it->second.is_string()) {
        plugin_name = it->second.as_string();
    }
    if (const auto it = obj.find("abi"); it != obj.end() && it->second.is_number()) {
        const auto declared = static_cast<std::uint32_t>(it->second.as_int64());
        if (declared != kDepreciationRulePortAbi) {
            refusals.push_back(std::format("{}: manifest ABI {} != expected {}", manifest_file.filename().string(),
                                           declared, kDepreciationRulePortAbi));
            return;
        }
    }
    const auto declared_features = manifestFeatures(parsed.value(), manifest_file, refusals);
    if (!declared_features.has_value()) { return; }

    const auto lib_it = obj.find("library");
    if (lib_it == obj.end() || !lib_it->second.is_string() || lib_it->second.as_string().empty()) {
        refusals.push_back(std::format("{}: manifest names no `library`", manifest_file.filename().string()));
        return;
    }
    const auto library_file = manifest_file.parent_path() / std::string{lib_it->second.as_string()};

    // THE SYMBOL IS CHECKED BEFORE dlopen, which runs static constructors: a
    // file that is not one of our plugins should be rejected without executing
    // any of its code.
    const auto exports_register = sensen::dl::elfHasExportedSymbol(library_file, kRegisterSymbol);
    if (exports_register.has_value() && !exports_register.value()) {
        refusals.push_back(std::format("{}: exports no {} (refused before dlopen)",
                                       library_file.filename().string(), kRegisterSymbol));
        return;
    }

    auto opened = sensen::dl::SharedLibrary::open(library_file);
    if (!opened.has_value()) {
        refusals.push_back(std::format("{}: {}", library_file.filename().string(),
                                       withoutDirectory(opened.error(), library_file)));
        return;
    }
    auto library = std::make_shared<sensen::dl::SharedLibrary>(std::move(opened.value()));

    const sensen::dl::PluginHandshakeSpec spec{
        .abi_symbol = kAbiSymbol,
        .build_id_symbol = kBuildIdSymbol,
        .register_symbol = kRegisterSymbol,
        .expected_abi = kDepreciationRulePortAbi,
        .expected_build_id = buildId(),
        .kind_label = "depreciation rule plugin",
    };
    const auto entry = sensen::dl::validatePluginHandshake(*library, spec);
    if (!entry.has_value()) {
        // Sanitised for the same reason: the handshake detail is built from the
        // loader's own strings and a symbol lookup failure can carry the path too.
        refusals.push_back(std::format("{}: {}", library_file.filename().string(),
                                       withoutDirectory(entry.error().detail, library_file)));
        return;
    }

    HostRegistrar sink{};
    sink.manifest = manifest_file;
    try {
        const auto register_entry = reinterpret_cast<RegisterEntry>(entry.value());
        register_entry(sink);
    } catch (const std::exception& e) {
        refusals.push_back(std::format("{}: threw during register: {}", library_file.filename().string(), e.what()));
        return;
    } catch (...) {
        refusals.push_back(std::format("{}: threw a non-exception during register", library_file.filename().string()));
        return;
    }
    for (const auto& problem : sink.problems) {
        refusals.push_back(std::format("{}: {}", library_file.filename().string(), problem));
    }
    if (sink.collected.empty()) {
        refusals.push_back(std::format("{}: registered no rule sets", library_file.filename().string()));
        return;
    }

    // THE CROSS-CHECK. The manifest is what feature discovery reports; the code
    // is what answers a call. If they disagree, the engine would advertise a
    // capability nothing implements, so the plugin is refused whole.
    std::vector<Feature> implemented;
    std::vector<std::string> names;
    for (const auto& rules : sink.collected) {
        names.emplace_back(rules->name());
        for (const auto f : rules->features()) { implemented.push_back(f); }
    }
    implemented = sortedUnique(std::move(implemented));
    if (implemented != declared_features.value()) {
        const auto join = [](const std::vector<Feature>& v) {
            std::string s;
            for (const auto f : v) {
                if (!s.empty()) { s += ","; }
                s += to_string(f);
            }
            return s;
        };
        refusals.push_back(std::format("{}: manifest features [{}] != implemented [{}] (refused)",
                                       manifest_file.filename().string(), join(declared_features.value()),
                                       join(implemented)));
        return;
    }

    reg.report.loaded.push_back(LoadedPlugin{
        .file = library_file,
        .plugin = plugin_name,
        .rule_sets = names,
        .features = implemented,
    });
    reg.libraries.push_back(std::move(library));
    for (auto& rules : sink.collected) { reg.rule_sets.push_back(std::move(rules)); }
}

}  // namespace

auto buildId() noexcept -> std::uint64_t { return sensen::dl::fnv1a64(kBuildStamp); }

auto buildIdText() noexcept -> std::string_view { return kBuildStamp; }

auto to_string(Feature f) noexcept -> std::string_view {
    switch (f) {
        case Feature::Section179: return "section_179";
        case Feature::BonusDepreciation: return "bonus_depreciation";
        case Feature::LuxuryAutoCap: return "luxury_auto_cap";
        case Feature::GvwrExemption: return "gvwr_exemption";
        case Feature::SuvSection179Cap: return "suv_section_179_cap";
    }
    return "unknown";
}

auto parseFeature(std::string_view name) noexcept -> std::optional<Feature> {
    if (name == "section_179") { return Feature::Section179; }
    if (name == "bonus_depreciation") { return Feature::BonusDepreciation; }
    if (name == "luxury_auto_cap") { return Feature::LuxuryAutoCap; }
    if (name == "gvwr_exemption") { return Feature::GvwrExemption; }
    if (name == "suv_section_179_cap") { return Feature::SuvSection179Cap; }
    return std::nullopt;
}

auto loadDepreciationRules() -> const LoadReport& {
    auto& reg = registry();
    const std::scoped_lock lock{reg.mu};
    if (reg.loaded) { return reg.report; }
    reg.loaded = true;

    reg.report.searched = searchPath();
    std::set<std::string> seen;
    for (const auto& dir : reg.report.searched) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) { continue; }
        std::vector<fs::path> manifests;
        for (const auto& entry : fs::directory_iterator{dir, ec}) {
            if (ec) { break; }
            if (entry.path().filename() == "manifest.json" || entry.path().extension() == ".json") {
                manifests.push_back(entry.path());
            }
        }
        // ORDER IS FIXED so two installed plugins resolve the same way on every
        // host; a directory iteration order is not a decision anyone made.
        std::ranges::sort(manifests);
        for (const auto& m : manifests) {
            const auto key = canonicalKey(m);
            if (!seen.insert(key).second) { continue; }
            loadOne(m, reg);
        }
    }
    return reg.report;
}

auto availableFeatures() -> std::vector<Feature> {
    const auto& report = loadDepreciationRules();
    std::vector<Feature> all;
    for (const auto& p : report.loaded) {
        for (const auto f : p.features) { all.push_back(f); }
    }
    return sortedUnique(std::move(all));
}

auto hasFeature(Feature f) -> bool {
    const auto all = availableFeatures();
    return std::ranges::find(all, f) != all.end();
}

auto ruleSetFor(int tax_year, std::span<const Feature> required) -> const RuleSet* {
    // Called for the side effect of a once-only load; the report it returns is
    // read through `loadDepreciationRules()` by callers that want it.
    static_cast<void>(loadDepreciationRules());
    auto& reg = registry();
    const std::scoped_lock lock{reg.mu};
    const RuleSet* best = nullptr;
    for (const auto& rules : reg.rule_sets) {
        const auto years = rules->supportedYears();
        if (std::ranges::find(years, tax_year) == years.end()) { continue; }
        const auto have = rules->features();
        const bool covers = std::ranges::all_of(required, [&have](const Feature f) {
            return std::ranges::find(have, f) != have.end();
        });
        if (!covers) { continue; }
        if (best == nullptr || rules->name() < best->name()) { best = rules.get(); }
    }
    return best;
}

}  // namespace mortgage_calculator::depreciation
