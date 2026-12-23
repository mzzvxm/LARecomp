#include "export.h"
#include "catalog_identity.h"
#include "catalog_publication.h"
#include "keyboard_availability.h"
#include "sha256.h"
#include "../mc_engine/input/key_bindings.h"
#include "../gpu/volumetrics_strength.h"
#include "../os/file_replace.h"

#include "../../documentation/contract/cpp/mini_json.h"
#include "../../documentation/contract/cpp/ui_expr_ref.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <ranges>
#include <stdexcept>

using namespace larecomp::settings_ui;
using namespace mcla_menu;
using toml::table;

namespace {

using Contract = larecomp::minijson::Json;
namespace expr = larecomp::uiexpr;

struct Checks {
    int count = 0;
    std::vector<std::string> failures;

    void operator()(bool pass, std::string_view description) {
        ++count;
        if (!pass) failures.emplace_back(description);
    }
};

Contract ReadContract(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path.string());
    const std::string bytes(std::istreambuf_iterator<char>(in), {});
    Contract document;
    std::string error;
    if (!larecomp::minijson::Parse(bytes, &document, &error) || !document.IsObject()) {
        throw std::runtime_error(path.string() + ": expected a JSON object " + error);
    }
    return document;
}

const Contract& Field(const Contract& node, std::string_view key) {
    static const Contract missing;
    const auto* field = node.Find(key);
    return field ? *field : missing;
}

void CheckCatalogIdentity(const auto& check, const table& doc, const Inputs& input) {
    const CatalogIdentity pinned{input.game_version, input.commit, input.exe_id};
    const CatalogIdentity unpinned{input.game_version, {}, input.exe_id};
    const auto json = Json(doc);
    check(CatalogMatchesBuild(json, pinned), "exact catalog is current");
    check(!CatalogMatchesBuild(json, unpinned), "commit-less build rejects a pinned catalog");
    check(!CatalogMatchesBuild(std::string_view(json).substr(0, json.find_last_of('}')), pinned),
          "truncated catalog is stale");
    const auto* generated_fields = doc["generated"].as_table();
    check(generated_fields != nullptr, "exported generated metadata is an object");
    if (!generated_fields) return;

    for (const auto* key : {"game_version", "exe_id", "commit"}) {
        auto changed = doc;
        auto& generated = *changed["generated"].as_table();
        generated.insert_or_assign(key, "different");
        check(!CatalogMatchesBuild(Json(changed), pinned), std::string("different generated.") + key + " is stale");
        generated.erase(key);
        check(!CatalogMatchesBuild(Json(changed), pinned), std::string("missing generated.") + key + " is stale");
        generated.insert(key, 42);
        check(!CatalogMatchesBuild(Json(changed), pinned), std::string("non-string generated.") + key + " is stale");
        if (std::string_view(key) == "commit") {
            check(!CatalogMatchesBuild(Json(changed), unpinned), "commit-less build rejects a malformed commit");
            generated.insert_or_assign(key, "");
            check(!CatalogMatchesBuild(Json(changed), unpinned), "commit-less build requires the commit field to be absent");
        }
    }
    for (const auto* key : {"generated", "schema", "schema_version", "min_reader", "expr_version", "settings", "tabs"}) {
        auto changed = doc;
        changed.erase(key);
        check(!CatalogMatchesBuild(Json(changed), pinned), std::string("missing ") + key + " is stale");
        changed.insert(key, "invalid");
        check(!CatalogMatchesBuild(Json(changed), pinned), std::string("invalid ") + key + " is stale");
    }
    for (const auto* key : {"schema_version", "min_reader", "expr_version"}) {
        auto changed = doc;
        changed.insert_or_assign(key, 2);
        check(!CatalogMatchesBuild(Json(changed), pinned), std::string("different ") + key + " is stale");
    }

    namespace fs = std::filesystem;
    const auto path = larecomp::os::UniqueTempPath(fs::temp_directory_path() / "settings-ui-test.json");
    auto previous = doc;
    previous["generated"].as_table()->insert_or_assign("commit", "0000000000000000000000000000000000000002");
    WriteDocument(path, Json(previous));
    int writes = 0;
    const auto publish = [&] {
        WriteDocument(path, json);
        ++writes;
    };
    check(RefreshCatalogIfStale(path, pinned, publish) && writes == 1,
          "first start refreshes the catalog for a different full commit with the same executable ID and label");
    const auto written = fs::last_write_time(path);
    check(!RefreshCatalogIfStale(path, pinned, publish) && writes == 1 && fs::last_write_time(path) == written,
          "second start of the same build preserves the catalog and its timestamp");
    check(Field(Field(ReadContract(path), "generated"), "commit").s == input.commit,
          "refreshed catalog records the exact full commit");
    const auto known = PatchKeyboardAvailability(json, {"F24"}, {"F1"}, {{"ui.bind.test", "F1", "F1"}});
    check(known.has_value(), "runtime snapshot can be published before the next start");
    if (known) WriteDocument(path, *known);
    int invalidations = 0;
    const auto invalidate = [&](const std::string& bytes) { WriteDocument(path, bytes); ++invalidations; };
    check(!RefreshCatalogAtStartup(path, pinned, publish, invalidate) && invalidations == 1 && writes == 1,
          "same-build startup invalidates without rebuilding the catalog");
    const auto restarted = ReadContract(path);
    const auto& keyboard = Field(restarted, "keyboard_bindings");
    check(!keyboard.BoolOr("unsupported_keys_known", true), "a same-build restart invalidates runtime availability");
    for (const char* key : {"unsupported_keys", "reserved_keys", "reserved_bindings"}) {
        const auto* array = keyboard.Find(key);
        check(array && array->IsArray() && array->a.empty(), std::string("restart clears ") + key);
    }
    check(!RefreshCatalogAtStartup(path, pinned, publish, invalidate) && invalidations == 1,
          "already unknown availability does not cause another write");
    if (known) WriteDocument(path, *known);
    bool startup_failed = false;
    try {
        RefreshCatalogAtStartup(path, pinned, publish, [](const std::string&) {
            throw std::runtime_error("injected catalog write failure");
        });
    } catch (const std::runtime_error&) { startup_failed = true; }
    std::ifstream after_failed_reset(path, std::ios::binary);
    const std::string after_failure(std::istreambuf_iterator<char>(after_failed_reset), {});
    const bool unchanged = after_failed_reset && after_failure == *known;
    after_failed_reset.close();
    check(startup_failed && unchanged, "a failed startup invalidation preserves the existing catalog");
    WriteDocument(path, json);
    const KeyboardAvailability snapshot{{"F24"}, {"F1"}, {{"ui.bind.test", "F1", "F1", "default"}}};
    const auto read_file = [&]() -> std::optional<std::string> {
        std::ifstream file(path, std::ios::binary);
        if (!file) return std::nullopt;
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
#ifdef _WIN32
    {
        bool denied_during_compare = false, denied_during_replace = false;
        const auto direct_writer_denied = [&] {
            HANDLE rival = CreateFileW(path.c_str(), GENERIC_WRITE,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            const bool denied = rival == INVALID_HANDLE_VALUE;
            if (!denied) CloseHandle(rival);
            return denied;
        };
        int comparisons = 0;
        const auto guarded_read = [&]() {
            if (++comparisons == 2) denied_during_compare = direct_writer_denied();
            return read_file();
        };
        const auto guarded_write = [&](const std::string& bytes) {
            denied_during_replace = direct_writer_denied();
            WriteGuardedDocument(path, bytes);
        };
        const auto stamp = PublishCatalogLocked(path, pinned, snapshot, guarded_read, guarded_write, [] {});
        check(stamp.has_value(), "guarded runtime publication replaces the real catalog");
        check(denied_during_compare && denied_during_replace,
              "direct writers are denied through comparison and replacement");
        check(Field(ReadContract(path), "keyboard_bindings").BoolOr("unsupported_keys_known", false),
              "guarded replacement publishes the snapshot");
        WriteDocument(path, json);
        auto lock_path = path;
        lock_path += ".lock";
        fs::remove(lock_path);
    }
#endif
    int published_writes = 0;
    const auto write_file = [&](const std::string& bytes) { WriteDocument(path, bytes); ++published_writes; };
    check(PublishCatalogAvailability(pinned, snapshot, read_file, write_file) && published_writes == 1,
          "runtime publication writes the real catalog");
    const auto published_doc = ReadContract(path);
    const auto* published_known = published_doc.Path("keyboard_bindings.unsupported_keys_known");
    check(published_known && published_known->IsBool() && published_known->b,
          "the published catalog is marked known");
    check(PublishCatalogAvailability(pinned, snapshot, read_file, write_file) && published_writes == 1,
          "an unchanged snapshot does not rewrite the catalog");
    WriteDocument(path, json);
    int reads = 0;
    const auto competing_read = [&]() -> std::optional<std::string> {
        if (++reads == 2) WriteDocument(path, json + " ");
        return read_file();
    };
    check(!PublishCatalogAvailability(pinned, snapshot, competing_read, write_file) && published_writes == 1,
          "runtime publication refuses a changed file");
    check(read_file() == json + " ", "the competing file remains intact");
    fs::remove(path);
}

using Choice = std::pair<std::string_view, std::string_view>;
constexpr Choice quality[] = {{"off", "OFF"}, {"high", "HIGH"}, {"ultra", "ULTRA"}};
constexpr Choice strength[] = {{"light", "1"}, {"default", "2"}, {"strong", "3"}, {"stronger", "4"}, {"strongest", "5"}};
constexpr Choice on_off[] = {{"off", "OFF"}, {"on", "ON"}};
constexpr std::string_view named_presets[] = {"vanilla", "enhanced", "enhanced_rt"};
constexpr std::string_view pbr_id = "PM_RxGpuPbr";
constexpr std::string_view pbr_setting = "mcla_gpu_pbr";
constexpr std::string_view pbr_preset_cells[] = {"false", "true", "true"};
constexpr std::string_view pbr_diagnostics[] = {"mcla_gpu_gbuffer_view", "mcla_gpu_gbuffer_texture_rows"};

struct BounceRow {
    const char* id;
    const char* setting;
    const char* label;
    std::span<const Choice> choices;
    std::array<std::string_view, 3> preset_cells;
    bool legacy_auto;
};
constexpr BounceRow bounce_rows[] = {
    {"PM_RxGpuSsgi", "mcla_gpu_ssgi", "BOUNCE LIGHT", quality, {"off", "off", "high"}, true},
    {"PM_RxGpuRtGi", "mcla_gpu_rt_gi", "BOUNCE LIGHT RT", quality, {"off", "off", "high"}, true},
    {"PM_RxGpuSsgiLevel", "mcla_gpu_ssgi_intensity", "BOUNCE STRENGTH", strength, {"default", "default", "default"}, false},
    {"PM_RxGpuLightBounce", "mcla_gpu_light_bounce", "LIGHT BOUNCE", on_off, {"off", "on", "on"}, false},
};

bool IsBounceSetting(std::string_view setting) {
    return setting.starts_with("mcla_gpu_ssgi") || setting.starts_with("mcla_gpu_rt_gi") ||
           setting.starts_with("mcla_gpu_light_bounce");
}

struct BounceEnv final : expr::Env {
    const Contract& machine;
    std::map<std::string, expr::Def, std::less<>> definitions;
    std::string ao = "off", screen = "off", rt = "off";
    bool no_update = false, replaced = false, pressure = false;

    BounceEnv(const Contract& machine, const Contract& defs) : machine(machine) {
        for (const auto* id : {"ao_on", "rt_gi_open", "bounce_on"}) {
            definitions[id].expr = std::make_shared<expr::Program>(expr::Parse(Field(defs, id).s));
        }
    }
    expr::Value Setting(std::string_view key) const override {
        if (key == "mcla_gpu_ao") return expr::Value::String(ao);
        if (key == "mcla_gpu_ssgi") return expr::Value::String(screen);
        if (key == "mcla_gpu_rt_gi") return expr::Value::String(rt);
        return {};
    }
    expr::Value Fact(std::string_view key) const override {
        if (no_update && key == "build.rt_gi_update_built") return expr::Value::Bool(false);
        if (replaced && key == "live.rt_gi_replaces_bounce") return expr::Value::Bool(true);
        if (pressure && key == "live.rt_gi_resource_pressure") return expr::Value::Bool(true);
        const auto* fact = machine.Path(key);
        if (fact && fact->IsString()) return expr::Value::String(fact->s);
        if (fact && fact->IsBool()) return expr::Value::Bool(fact->b);
        return {};
    }
    expr::Value Renderer() const override { return expr::Value::String("native"); }
    const expr::AutoDescriptor* Auto(std::string_view) const override { return nullptr; }
    const expr::Def* DefOf(std::string_view key) const override {
        const auto it = definitions.find(key);
        return it == definitions.end() ? nullptr : &it->second;
    }
};

void CheckBounceState(Checks& check, const Contract& row, const BounceEnv& env, bool enabled,
                      std::string_view suffix, std::string_view scenario) {
    const auto description = row.StringOr("id", "missing row") + " " + std::string(scenario);
    const auto* hidden = row.Find("hidden_unless");
    check(!hidden || expr::ListedUnlessFalse(expr::Evaluate(expr::Parse(hidden->s), env)), description + " listed");
    for (const auto& state : Field(row, "states").a) {
        const auto when = expr::Parse(Field(state, "when").s);
        check(when.ok && !when.unsupported_call, description + " state expression");
        if (!expr::Matches(expr::Evaluate(when, env))) continue;
        check(state.BoolOr("enabled", true) == enabled && Field(state, "suffix").s == suffix, description + " state");
        return;
    }
    check(enabled && suffix.empty(), description + " state");
}

struct BounceMachine {
    const char* name;
    Contract facts;
    bool rt;
};

Checks CheckBounceExport(const Contract& doc, std::span<const BounceMachine> machines) {
    Checks check;
    std::array<const Contract*, std::size(bounce_rows)> rows{};
    std::array<int, std::size(bounce_rows)> occurrences{};
    const auto& settings = Field(doc, "settings");
    const auto& presets = Field(doc, "presets");
    const auto& items = Field(presets, "items");
    bool found_quarter_size = false;
    for (const auto& tab : Field(doc, "tabs").a) {
        for (const auto& section : Field(tab, "sections").a) {
            for (const auto& row : Field(section, "rows").a) {
                const auto& id = Field(row, "id").s;
                const auto& key = Field(row, "setting").s;
                const auto* expected = std::ranges::find(bounce_rows, id, &BounceRow::id);
                if (expected != std::end(bounce_rows)) {
                    const auto index = expected - bounce_rows;
                    rows[index] = &row;
                    ++occurrences[index];
                    check(Field(tab, "id").s == "gfx" && Field(tab, "label").s == "GRAPHICS" &&
                          Field(section, "id").s == "lighting" && Field(section, "source_menu").s == "RxLightingMenu" &&
                          Field(section, "label").s == "LIGHTING AND SHADOWS", id + " page");
                    check(!tab.BoolOr("debug", false) && !section.BoolOr("debug", false) &&
                          !row.BoolOr("debug", false), id + " player visibility");
                } else if (IsBounceSetting(key)) {
                    found_quarter_size |= id == "PM_RxDbgSsgiQuarter" && key == "mcla_gpu_ssgi_quarter";
                    check(Field(settings, key).BoolOr("debug", false) && tab.BoolOr("debug", false) &&
                          section.BoolOr("debug", false) && row.BoolOr("debug", false), id + " debug visibility");
                }
            }
        }
    }
    check(found_quarter_size, "quarter-size bounce has a diagnostic row");
    check(Field(settings, "mcla_gpu_ssgi_strength").BoolOr("debug", false), "raw SSGI strength override is diagnostic");

    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& expected = bounce_rows[i];
        const std::string id(expected.id);
        check(occurrences[i] == 1, id + " occurs once");
        if (!rows[i]) continue;
        const auto& row = *rows[i];
        const auto& setting = Field(settings, expected.setting);
        check(Field(row, "setting").s == expected.setting && Field(row, "label").s == expected.label &&
              Field(row, "kind").s == "choice", id + " binding and label");
        check(Field(row, "apply").s == "live" && Field(setting, "life").s == "live" &&
              Field(setting, "type").s == "string" && !setting.BoolOr("debug", true), id + " live player setting");
        const auto& renderers = Field(row, "renderers").a;
        check(renderers.size() == 1 && renderers[0].s == "native", id + " native renderer");
        if (const auto* surfaces = row.Find("surfaces")) {
            check(std::ranges::count(surfaces->a, "launcher", &Contract::s) == 1 &&
                  std::ranges::count(surfaces->a, "game", &Contract::s) == 1, id + " game and launcher surfaces");
        }
        const auto& values = Field(row, "values").a;
        check(std::ranges::equal(values, expected.choices, [](const Contract& value, const Choice& choice) {
            return Field(value, "id").s == choice.first && Field(value, "label").s == choice.second && !value.Find("when");
        }), id + " choice IDs and labels");
        if (expected.legacy_auto) {
            check(Field(row, "decode").s == std::string("resolved(s.") + expected.setting + ")", id + " legacy choice decoding");
        }
        const auto& allowed = Field(setting, "allowed").a;
        check(allowed.size() == expected.choices.size() + expected.legacy_auto &&
              (!expected.legacy_auto || allowed.front().s == "auto") &&
              std::ranges::equal(std::span(allowed).subspan(expected.legacy_auto), expected.choices,
                                 [](const Contract& value, const Choice& choice) { return value.s == choice.first; }),
              id + " allowed setting values");
        check(std::ranges::count(Field(presets, "covers").a, expected.setting, &Contract::s) == 1, id + " covered by presets");
        for (size_t p = 0; p < std::size(named_presets); ++p) {
            const auto& cells = Field(Field(items, named_presets[p]), "values");
            check(Field(cells, expected.setting).s == expected.preset_cells[p], id + " " + std::string(named_presets[p]) + " cell");
        }
    }
    if (std::ranges::find(rows, nullptr) != rows.end()) return check;
    const auto& [screen, rt, strength_row, moving] = rows;
    const auto& enhanced_rt = Field(items, "enhanced_rt");
    const auto needs = expr::Parse(Field(enhanced_rt, "needs").s);
    check(needs.ok && !Field(enhanced_rt, "needs_reason").s.empty(), "ENHANCED RT explains its capability requirement");

    for (const auto& machine : machines) {
        const std::string name(machine.name);
        BounceEnv env(machine.facts, Field(doc, "defs"));
        check(expr::Matches(expr::Evaluate(needs, env)) == machine.rt, name + " ENHANCED RT availability");
        const auto state = [&](const Contract& row, bool enabled, std::string_view suffix, std::string_view scenario) {
            CheckBounceState(check, row, env, enabled, suffix, name + " " + std::string(scenario));
        };
        state(*screen, false, "", "AO off");
        state(*rt, machine.rt, machine.rt ? "" : " (NO RT GPU)", "RT capability");
        state(*strength_row, false, "", "both GI modes off");
        state(*moving, true, "", "AO and GI off");

        env.ao = "on";
        env.screen = "high";
        state(*screen, true, "", "screen bounce on");
        state(*strength_row, true, "", "screen bounce alone");

        env.screen = "off";
        env.rt = "high";
        env.replaced = env.pressure = machine.rt;
        state(*screen, true, machine.rt ? " (REPLACED)" : "", "RT replacement");
        state(*rt, machine.rt, machine.rt ? " (VRAM)" : " (NO RT GPU)", "RT warning");
        env.ao = "off";
        state(*screen, false, machine.rt ? " (REPLACED)" : "", "RT replacement with AO off");
        state(*strength_row, machine.rt, "", "RT bounce alone");

        env.no_update = true;
        state(*rt, false, machine.rt ? " (NOT READY)" : " (NO RT GPU)", "RT update missing");
        state(*strength_row, false, "", "RT bounce unavailable");
    }
    return check;
}

Contract& MutableField(Contract& object, std::string_view key) {
    for (auto& [name, value] : std::views::reverse(object.o)) {
        if (name == key) return value;
    }
    throw std::runtime_error("mutation needs field " + std::string(key));
}

Contract& NamedEntry(Contract& array, std::string_view id) {
    for (auto& entry : array.a) {
        if (Field(entry, "id").s == id) return entry;
    }
    throw std::runtime_error("mutation needs entry " + std::string(id));
}

Checks CheckBounceMutations(const Contract& doc, std::span<const BounceMachine> machines) {
    Checks check;
    const auto lighting = [](Contract& copy, std::string_view page) -> Contract& {
        auto& gfx = NamedEntry(MutableField(copy, "tabs"), "gfx");
        return NamedEntry(MutableField(gfx, "sections"), page);
    };
    const auto rejects = [&](std::string_view mutation, std::string_view expected, auto change) {
        auto copy = doc;
        change(copy);
        const auto result = CheckBounceExport(copy, machines);
        check(std::ranges::find(result.failures, expected) != result.failures.end(), mutation);
    };
    rejects("drop screen bounce row", "PM_RxGpuSsgi occurs once", [&](Contract& copy) {
        auto& rows = MutableField(lighting(copy, "lighting"), "rows");
        std::erase_if(rows.a, [](const auto& row) { return Field(row, "id").s == "PM_RxGpuSsgi"; });
    });
    rejects("move light bounce to Display", "PM_RxGpuLightBounce page", [&](Contract& copy) {
        auto& rows = MutableField(lighting(copy, "lighting"), "rows");
        auto& display = MutableField(lighting(copy, "display"), "rows");
        display.a.push_back(NamedEntry(rows, "PM_RxGpuLightBounce"));
        std::erase_if(rows.a, [](const auto& row) { return Field(row, "id").s == "PM_RxGpuLightBounce"; });
    });
    rejects("use RT rung for the capability guard", "PM_RxGpuRtGi Steam Deck Vulkan RT capability state", [&](Contract& copy) {
        auto& rows = MutableField(lighting(copy, "lighting"), "rows");
        auto& states = MutableField(NamedEntry(rows, "PM_RxGpuRtGi"), "states");
        const auto no_rt = std::ranges::find_if(states.a, [](const auto& state) {
            return Field(state, "suffix").s == " (NO RT GPU)";
        });
        if (no_rt == states.a.end()) throw std::runtime_error("mutation needs NO RT GPU state");
        MutableField(*no_rt, "when").s = "gpu.rt_rung == 'none'";
    });
    rejects("change the ENHANCED RT screen bounce cell", "PM_RxGpuSsgi enhanced_rt cell", [](Contract& copy) {
        auto& items = MutableField(MutableField(copy, "presets"), "items");
        auto& values = MutableField(MutableField(items, "enhanced_rt"), "values");
        MutableField(values, "mcla_gpu_ssgi").s = "off";
    });
    rejects("leak quarter-size bounce into Lighting", "PM_RxDbgSsgiQuarter debug visibility", [&](Contract& copy) {
        auto& debug = NamedEntry(MutableField(copy, "tabs"), "debug");
        for (auto& section : MutableField(debug, "sections").a) {
            auto& rows = MutableField(section, "rows").a;
            const auto entry = std::ranges::find_if(rows, [](const auto& row) {
                return Field(row, "id").s == "PM_RxDbgSsgiQuarter";
            });
            if (entry == rows.end()) continue;
            auto leaked = std::move(*entry);
            rows.erase(entry);
            MutableField(leaked, "debug").b = false;
            MutableField(lighting(copy, "lighting"), "rows").a.push_back(std::move(leaked));
            return;
        }
        throw std::runtime_error("mutation needs quarter-size bounce row");
    });
    return check;
}

int CheckBounceDump(const std::filesystem::path& dump, const std::filesystem::path& examples) {
    const auto doc = ReadContract(dump);
    const BounceMachine machines[] = {
        {"GTX 1080 probe", ReadContract(examples / "machine.probe-no-rt.example.json"), false},
        {"RTX 5080 D3D12", ReadContract(examples / "fleet/rtx5080-d3d12.machine.json"), true},
        {"RTX 5080 Vulkan", ReadContract(examples / "fleet/rtx5080-vulkan.machine.json"), true},
        {"Steam Deck Vulkan", ReadContract(examples / "fleet/steam-deck.machine.json"), true},
    };
    const auto check = CheckBounceExport(doc, machines);
    for (const auto& failure : check.failures) std::cerr << "FAIL " << failure << '\n';
    std::cout << check.count << " bounce checks, " << check.failures.size() << " failed\n";
    if (!check.failures.empty()) return 1;
    const auto mutations = CheckBounceMutations(doc, machines);
    for (const auto& escaped : mutations.failures) std::cerr << "FAIL mutation escaped: " << escaped << '\n';
    std::cout << mutations.count - mutations.failures.size() << '/' << mutations.count << " bounce mutations caught\n";
    return !mutations.failures.empty();
}

Checks CheckPbrExport(const Contract& doc) {
    Checks check;
    check(Field(doc, "schema_version").n == 1, "PBR uses version 1");
    const auto& settings = Field(doc, "settings");
    const auto& setting = Field(settings, pbr_setting);
    check(Field(setting, "type").s == "bool" && Field(setting, "default").s == "true" &&
          !setting.BoolOr("no_save", true) && !setting.BoolOr("debug", true), "PBR saved player toggle defaults on");
    check(Field(setting, "life").s == "live", "PBR setting lifecycle");
    std::array<bool, std::size(pbr_diagnostics)> diagnostic_controls{};
    int occurrences = 0;
    for (const auto& tab : Field(doc, "tabs").a) {
        for (const auto& section : Field(tab, "sections").a) {
            for (const auto& row : Field(section, "rows").a) {
                const auto& key = Field(row, "setting").s;
                for (size_t i = 0; i < std::size(pbr_diagnostics); ++i) {
                    const auto diagnostic = pbr_diagnostics[i];
                    diagnostic_controls[i] |= key == diagnostic ||
                        std::ranges::any_of(Field(row, "variants").a, [diagnostic](const Contract& variant) {
                            return Field(variant, "setting").s == diagnostic;
                        });
                }
                const auto& id = Field(row, "id").s;
                if (id != pbr_id && key != pbr_setting) continue;
                ++occurrences;
                check(Field(tab, "id").s == "gfx" && Field(tab, "label").s == "GRAPHICS" &&
                      Field(section, "id").s == "lighting" && Field(section, "source_menu").s == "RxLightingMenu" &&
                      Field(section, "label").s == "LIGHTING AND SHADOWS", "PBR page");
                check(id == pbr_id && key == pbr_setting && Field(row, "kind").s == "bool" &&
                      Field(row, "label").s == "PHYSICALLY BASED LIGHTING" && Field(row, "default").s == "true" &&
                      !row.BoolOr("inverted", false), "PBR toggle binding");
                check(!Field(row, "help").s.empty(), "PBR player help");
                check(Field(row, "apply").s == "live", "PBR row lifecycle");
                const auto& renderers = Field(row, "renderers").a;
                check(renderers.size() == 1 && renderers.front().s == "native", "PBR native renderer");
                const auto* surfaces = row.Find("surfaces");
                check(!surfaces || (surfaces->a.size() == 2 &&
                      std::ranges::count(surfaces->a, "game", &Contract::s) == 1 &&
                      std::ranges::count(surfaces->a, "launcher", &Contract::s) == 1), "PBR game and launcher surfaces");
                check(!tab.BoolOr("debug", false) && !section.BoolOr("debug", false) && !row.BoolOr("debug", false) &&
                      !row.Find("hidden_unless") && !row.Find("states") && !row.Find("variants"), "PBR player visibility");
            }
        }
    }
    check(occurrences == 1, "PBR occurs once");
    for (size_t i = 0; i < std::size(pbr_diagnostics); ++i) {
        const auto key = pbr_diagnostics[i];
        check(Field(settings, key).BoolOr("debug", false), std::string(key) + " is diagnostic");
        check(!diagnostic_controls[i], std::string(key) + " has no control");
    }

    const auto& presets = Field(doc, "presets");
    const auto& items = Field(presets, "items");
    check(std::ranges::count(Field(presets, "covers").a, pbr_setting, &Contract::s) == 1, "PBR covered by presets");
    for (size_t p = 0; p < std::size(named_presets); ++p) {
        const auto& cells = Field(Field(items, named_presets[p]), "values");
        check(Field(cells, pbr_setting).s == pbr_preset_cells[p], "PBR " + std::string(named_presets[p]) + " cell");
    }
    const auto& custom = Field(items, "custom");
    check(custom.IsObject() && !custom.Find("values"), "PBR CUSTOM has no fixed values");
    const auto& flip = Field(presets, "flip");
    const auto& writes = Field(flip, "writes").a;
    check(Field(flip, "to").s == "custom" && writes.size() == 1 &&
          Field(writes.front(), "setting").s == "mcla_gpu_preset_from" && Field(writes.front(), "value").s == "$previous",
          "PBR edit preserves preset origin");
    return check;
}

Checks CheckPbrMutations(const Contract& doc) {
    Checks check;
    const auto rows = [](Contract& copy, std::string_view page) -> Contract& {
        auto& gfx = NamedEntry(MutableField(copy, "tabs"), "gfx");
        return MutableField(NamedEntry(MutableField(gfx, "sections"), page), "rows");
    };
    const auto rejects = [&](std::string_view mutation, std::string_view expected, auto change) {
        auto copy = doc;
        change(copy);
        const auto result = CheckPbrExport(copy);
        check(std::ranges::find(result.failures, expected) != result.failures.end(), mutation);
    };
    for (size_t p = 0; p < std::size(named_presets); ++p) {
        const std::string cell = "PBR " + std::string(named_presets[p]) + " cell";
        rejects("flip " + cell, cell, [&](Contract& copy) {
            auto& items = MutableField(MutableField(copy, "presets"), "items");
            auto& values = MutableField(MutableField(items, named_presets[p]), "values");
            MutableField(values, pbr_setting).s = pbr_preset_cells[p] == "true" ? "false" : "true";
        });
    }
    rejects("assign CUSTOM fixed values", "PBR CUSTOM has no fixed values", [](Contract& copy) {
        auto& items = MutableField(MutableField(copy, "presets"), "items");
        auto& custom = MutableField(items, "custom");
        custom.o.emplace_back("values", Field(Field(items, "vanilla"), "values"));
    });
    rejects("require restart for the PBR setting", "PBR setting lifecycle", [](Contract& copy) {
        auto& setting = MutableField(MutableField(copy, "settings"), pbr_setting);
        MutableField(setting, "life").s = "restart";
    });
    rejects("require restart for the PBR row", "PBR row lifecycle", [&](Contract& copy) {
        MutableField(NamedEntry(rows(copy, "lighting"), pbr_id), "apply").s = "restart";
    });
    rejects("move PBR to Display", "PBR page", [&](Contract& copy) {
        auto& lighting = rows(copy, "lighting");
        rows(copy, "display").a.push_back(NamedEntry(lighting, pbr_id));
        std::erase_if(lighting.a, [](const auto& row) { return Field(row, "id").s == pbr_id; });
    });
    for (const auto key : pbr_diagnostics) {
        rejects("expose " + std::string(key), std::string(key) + " has no control", [&](Contract& copy) {
            auto& lighting = rows(copy, "lighting");
            auto leaked = NamedEntry(lighting, pbr_id);
            MutableField(leaked, "id").s = "PM_UnexpectedPbrDiagnostic";
            MutableField(leaked, "setting").s = key;
            lighting.a.push_back(std::move(leaked));
        });
    }
    rejects("remove the native renderer filter", "PBR native renderer", [&](Contract& copy) {
        auto& row = NamedEntry(rows(copy, "lighting"), pbr_id);
        std::erase_if(row.o, [](const auto& entry) { return entry.first == "renderers"; });
    });
    rejects("hide PBR from the launcher", "PBR game and launcher surfaces", [&](Contract& copy) {
        auto& row = NamedEntry(rows(copy, "lighting"), pbr_id);
        Contract surface;
        surface.type = Contract::Type::kString;
        surface.s = "game";
        Contract game_only;
        game_only.type = Contract::Type::kArray;
        game_only.a.push_back(std::move(surface));
        row.o.emplace_back("surfaces", std::move(game_only));
    });
    return check;
}

int CheckPbrDump(const std::filesystem::path& dump) {
    const auto doc = ReadContract(dump);
    const auto check = CheckPbrExport(doc);
    for (const auto& failure : check.failures) std::cerr << "FAIL " << failure << '\n';
    std::cout << check.count << " PBR checks, " << check.failures.size() << " failed\n";
    if (!check.failures.empty()) return 1;
    const auto mutations = CheckPbrMutations(doc);
    for (const auto& escaped : mutations.failures) std::cerr << "FAIL mutation escaped: " << escaped << '\n';
    std::cout << mutations.count - mutations.failures.size() << '/' << mutations.count << " PBR mutations caught\n";
    return !mutations.failures.empty();
}

struct XessLauncherEnv final : expr::Env {
    std::map<std::string, expr::Def, std::less<>> definitions;
    bool fg = true, xell = true;
    std::optional<bool> same = true;

    explicit XessLauncherEnv(const table& rules) {
        for (const char* id : {"xess_fg_supported", "xess_fg_eligible"}) {
            const auto text = rules["defs"][id].value_or(std::string{});
            definitions[id].expr = std::make_shared<expr::Program>(expr::Parse(text));
        }
        definitions["display_mode"].expr = std::make_shared<expr::Program>(expr::Parse("'borderless'"));
    }
    expr::Value Setting(std::string_view key) const override {
        if (key == "mcla_gpu_frame_generation") return expr::Value::String("off");
        if (key == "mcla_gpu_low_latency") return expr::Value::String("on");
        return {};
    }
    expr::Value Fact(std::string_view key) const override {
        if (key == "os.name") return expr::Value::String("windows");
        if (key == "api.name") return expr::Value::String("d3d12");
        if (key == "features.frame_generation.xess") return expr::Value::Bool(fg);
        if (key == "features.latency.xell_fg") return expr::Value::Bool(xell);
        if (key == "features.latency.xell" || key == "features.latency.xell_listed") return expr::Value::Bool(xell);
        if (key == "features.latency.xell_display_same" && same) return expr::Value::Bool(*same);
        return {};
    }
    expr::Value Renderer() const override { return expr::Value::String("native"); }
    const expr::AutoDescriptor* Auto(std::string_view) const override { return nullptr; }
    const expr::Def* DefOf(std::string_view key) const override {
        const auto it = definitions.find(key);
        return it == definitions.end() ? nullptr : &it->second;
    }
};

int CheckXessLauncherParity(const std::filesystem::path& path) {
    const auto rules = toml::parse_file(path.string());
    const auto* values = rules["rows"]["PM_RxGpuFrameGen"]["values"].as_array();
    if (!values) return 1;
    std::string when;
    for (const auto& value : *values) {
        if (const auto* item = value.as_table(); item && (*item)["id"].value_or("") == std::string_view("xess"))
            when = (*item)["when"].value_or(std::string{});
    }
    const auto condition = expr::Parse(when);
    if (!condition.ok || condition.unsupported_call) return 1;
    XessLauncherEnv env(rules);
    int failed = 0;
    const auto check = [&](bool expected, const char* label) {
        if (expr::Matches(expr::Evaluate(condition, env)) != expected) {
            std::cerr << "FAIL " << label << '\n'; ++failed;
        }
    };
    check(true, "launcher offers the verified XeSS capability without live facts");
    env.same = false; check(false, "launcher refuses a known cross-adapter display");
    env.same.reset(); check(true, "unknown display does not erase capability");
    env.xell = false; check(false, "missing XeLL runtime is not offered");
    env.xell = true; env.fg = false; check(false, "unsupported FG device is not offered");
    const auto* states = rules["rows"]["PM_RxGpuXeLL"]["states"].as_array();
    if (!states) return 1;
    const auto standalone_state = [&]() -> std::string {
        for (const auto& item : *states) {
            const auto* state = item.as_table();
            if (!state) continue;
            const auto program = expr::Parse((*state)["when"].value_or(std::string{}));
            if (program.ok && expr::Matches(expr::Evaluate(program, env)))
                return (*state)["suffix"].value_or(std::string{});
        }
        return {};
    };
    env.fg = true; env.same.reset();
    if (standalone_state() != "") { std::cerr << "FAIL launcher allows XeLL with unknown display\n"; ++failed; }
    env.same = false;
    if (standalone_state() != " (DISPLAY)") { std::cerr << "FAIL launcher refuses cross-adapter XeLL\n"; ++failed; }
    std::cout << "XeSS launcher parity: " << failed << " failure(s)\n";
    return failed != 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--xess-parity") {
        try { return CheckXessLauncherParity(argv[2]); }
        catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 2; }
    }
    if (argc > 1 && std::string_view(argv[1]) == "--pbr-export") {
        if (argc != 3) {
            std::cerr << "usage: larecomp_settings_ui_test --pbr-export <settings-ui.json>\n";
            return 2;
        }
        try {
            return CheckPbrDump(argv[2]);
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << error.what() << '\n';
            return 2;
        }
    }
    if (argc > 1 && std::string_view(argv[1]) == "--bounce-export") {
        if (argc < 3 || argc > 4) {
            std::cerr << "usage: larecomp_settings_ui_test --bounce-export <settings-ui.json> [contract examples dir]\n";
            return 2;
        }
        try {
            return CheckBounceDump(argv[2], argc == 4 ? argv[3] : "documentation/contract/examples");
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << error.what() << '\n';
            return 2;
        }
    }
    int checks = 0;
    int failed = 0;
    const auto check = [&](bool pass, std::string_view description) {
        ++checks;
        if (!pass) {
            ++failed;
            std::cerr << "FAIL " << description << '\n';
        }
    };
    const auto metadata = [](const char* type, const char* value, const char* life = "live") {
        return table{{"type", type}, {"default", value}, {"life", life}};
    };
    const table catalog{
        {"enabled", metadata("bool", "true")},
        {"mcla_gpu_shadow_filter", metadata("string", "auto")},
        {"mcla_gpu_rt_shadows", metadata("string", "auto")},
        {"traffic_unspawn_dist", metadata("number", "0")},
        {"step", metadata("number", "0", "restart")},
    };
    constexpr double steps[] = {0, 0.5, 1};
    constexpr double distance[] = {0, 250.5};
    constexpr const char* modes[] = {"auto", "game", "soft", "pcss"};
    constexpr const char* labels[] = {"AUTO", "GAME", "SOFT", "PCSS"};
    const Menu menus[] = {
        {"tab", "Hub", "GRAPHICS", "Picture settings", false,
            {Submenu("PM_Open", "DETAIL", "Detail")}},
        {"detail", "Detail", "DETAIL", nullptr, false,
            {Bool("PM_Enabled", "enabled", "ENABLED: ", true),
             NativeOnly(Str("PM_Filter", "mcla_gpu_shadow_filter", "FILTER: ", modes, labels, 4)),
             Dbl("PM_Range", "traffic_unspawn_dist", "RANGE: ", distance, 2, "%gM"),
             Dbl("PM_Step", "step", "STEP: ", steps, 3, "%.1fX", " (NEXT START)", "STOCK"),
             Str("PM_Mode", "step", "MODE: ", nullptr, nullptr, 0)}},
    };
    const Inputs input{
        "test", "0000000000000000000000000000000000000001", "test:id",
        R"(
[rows.PM_Open]
help = "Open the detail menu."
[rows.PM_Enabled]
help = "Choose whether to enable the effect."
[rows.PM_Filter]
help = "Choose a shadow filter."
native = "kFilter"
[rows.PM_Filter.value.game]
title = "Game's Own"
[rows.PM_Range]
help = "Sets traffic range."
[rows.PM_Step]
help = "Choose the step."
[rows.PM_Mode]
help = "Choose the mode."
)",
        R"(
[[tabs]]
id = "launcher"
label = "EXTRAS"
[[tabs.sections]]
id = "other"
label = "OTHER"
[[tabs.sections.rows]]
id = "L_step"
label = "STEP"
kind = "number"
surfaces = ["launcher"]
setting = "step"
help = "Choose the step."
)",
        R"(
[defs]
available = "api.car_rt ?? false"
[value_sets.filters]
values = [{id = "auto", label = "AUTO"}, {id = "game", label = "GAME"}, {id = "soft", label = "SOFT"}, {id = "pcss", label = "PCSS"}]
[rows.PM_Filter]
hidden_unless = "gpu.class != 'low'"
values_ref = "filters"
[rows.PM_Filter.value.pcss]
when = "features.pcss"
[rows.PM_Range]
states = [{when = "live.hdr_active ?? false", enabled = false, reason = "HDR controls this setting."}]
values_from = {generator = "local.range", pause_only = true}
fallback_values = [{id = "0", label = "AUTO"}, {id = "250.5", label = "250.5M"}]
[[rows.PM_Mode.variants]]
when = "renderer == 'native'"
setting = "mcla_gpu_shadow_filter"
values_from = {generator = "local.filter", pause_only = true}
fallback_values = [{id = "game", label = "GAME", when = "features.pcss"}]
[[rows.PM_Mode.variants]]
when = "true"
values_from = {generator = "render_scale.shares", args = {renderer = "xenia"}}
fallback_values = [{id = "1", label = "100%"}]
)",
        "",
        "1.336.600",
    };
    const auto doc = BuildDocument(catalog, menus, input);
    check(!doc.contains("keyboard_bindings"), "an older catalog has no keyboard action extension");
    auto keyboard_catalog = catalog;
    for (const auto& action : larecomp::bindings::actions())
        keyboard_catalog.insert(action.setting, metadata("string", std::string(action.defaults).c_str()));
    for (int i = 1; i <= 5; ++i)
        keyboard_catalog.insert("kb_drive_camera_" + std::to_string(i) + "_view", metadata("string", "0"));
    keyboard_catalog.insert("kb_drive_camera_keys", metadata("string", "1,2,3,4,5"));
    keyboard_catalog.insert("kb_drive_camera_views", metadata("string", "4,0,3,2,1"));
    keyboard_catalog.insert("kb_drive_camera_migrated", metadata("bool", "false"));
    const auto keyboard_doc = BuildDocument(keyboard_catalog, menus, input);
    if (argc == 3 && std::string_view(argv[1]) == "--keyboard-export") WriteDocument(argv[2], Json(keyboard_doc));
    const auto keyboard = keyboard_doc["keyboard_bindings"];
    check(keyboard["version"].value_or(0) == 1, "keyboard extension has its own version");
    check(!keyboard["unsupported_keys_known"].value_or(true) &&
          keyboard["unsupported_keys"].as_array() && keyboard["unsupported_keys"].as_array()->empty() &&
           keyboard["reserved_keys"].as_array() && keyboard["reserved_keys"].as_array()->empty() &&
           keyboard["reserved_bindings"].as_array() && keyboard["reserved_bindings"].as_array()->empty(),
          "headless export leaves runtime key restrictions unknown");
    const auto* key_names = keyboard["key_names"].as_array();
    bool mouse_alias = false;
    if (key_names) for (const auto& value : *key_names) {
        const auto* name = value.as_table();
        if (name && (*name)["name"].value_or("") == std::string_view("Mouse1"))
            mouse_alias = (*name)["canonical"].value_or("") == std::string_view("LMB") &&
                          (*name)["identity"].value_or(0) == 1 && (*name)["case_insensitive"].value_or(false);
    }
    check(mouse_alias, "key identities and case-insensitive mouse aliases exported");
    const auto* keyboard_actions = keyboard["actions"].as_array();
    check(keyboard_actions && keyboard_actions->size() == 43, "complete ordered keyboard action list");
    if (keyboard_actions && keyboard_actions->size() == 43) {
        const auto& first = *(*keyboard_actions)[0].as_table();
        const auto& camera = *(*keyboard_actions)[10].as_table();
        const auto& special = *(*keyboard_actions)[24].as_table();
        const auto& accept = *(*keyboard_actions)[29].as_table();
        const auto& last = *(*keyboard_actions)[42].as_table();
        check(first["id"].value_or("") == std::string_view("drive.accelerate") &&
              first["name"].value_or("") == std::string_view("Accelerate") &&
              first["setting"].value_or("") == std::string_view("kb_drive_gas") &&
              first["default"].value_or("") == std::string_view("W,Up"), "first action identity and full default");
        check(camera["view_setting"].value_or("") == std::string_view("kb_drive_camera_1_view") &&
              camera["default_view"].value_or(-1) == 4, "camera action includes its target view");
        check(special["id"].value_or("") == std::string_view("drive.special") &&
              special["name"].value_or("") == std::string_view("Special Ability") &&
              special["setting"].value_or("") == std::string_view("kb_drive_special") &&
              special["default"].value_or("") == std::string_view("F") &&
              special["group"].value_or("") == std::string_view("driving") &&
              special["description"].value_or("") == std::string_view("Keys or mouse buttons for Special Ability."),
              "special ability row exported");
        check(accept["id"].value_or("") == std::string_view("menu.accept") &&
              accept["required"].value_or(false), "required menu action exported");
        const auto* contexts = accept["contexts"].as_array();
        check(contexts && contexts->size() == 2 && (*contexts)[0].value_or("") == std::string_view("menu") &&
              (*contexts)[1].value_or("") == std::string_view("title"), "active contexts exported in order");
        check(last["group"].value_or("") == std::string_view("extra") &&
              last["intercepts"].value_or(false) &&
              last["description"].value_or(std::string_view{}).find("Customize") != std::string_view::npos,
              "extra buttons exported as interceptors with a description");
    }
    check(keyboard_doc["schema_version"].value_or(0) == 1 && keyboard_doc["min_reader"].value_or(0) == 1,
          "extension does not raise the existing reader gate");
    check(keyboard["legacy_camera"]["active_limit"].value_or(0) == 5 &&
          keyboard["legacy_camera"]["keys"].value_or("") == std::string_view("kb_drive_camera_keys"),
          "legacy camera sources are identified for readers");
    check(keyboard["conflicts"]["default"].value_or("") == std::string_view("cancel") &&
          keyboard["conflicts"]["share_disjoint_contexts"].value_or(false) &&
          keyboard["capture"]["backspace"].value_or("") == std::string_view("clear"), "shared interaction rules are exported");
    const auto* mapper_order = keyboard["menu_mapper"]["order"].as_array();
    bool mapper_matches = mapper_order && mapper_order->size() == larecomp::bindings::kMenuMapperOrder.size();
    if (mapper_matches) for (size_t i = 0; i < mapper_order->size(); ++i)
        mapper_matches = mapper_matches && (*mapper_order)[i].value_or("") ==
            larecomp::bindings::actions()[larecomp::bindings::kMenuMapperOrder[i]].id;
    check(keyboard["menu_mapper"]["capacity"].value_or(0) == 34 && mapper_matches,
          "menu mapper capacity and action order are exported for required-key checks");
    check(CatalogMatchesBuild(Json(keyboard_doc), {input.game_version, input.commit, input.exe_id}),
          "existing reader accepts the additive field");
    const auto json = Json(doc);
    const auto again = Json(BuildDocument(catalog, menus, input));
    check(json == again, "successive builds produce identical bytes");
    CheckCatalogIdentity(check, keyboard_doc, input);
    auto commitless = input;
    commitless.commit = {};
    check(CatalogMatchesBuild(Json(BuildDocument(catalog, menus, commitless)), {input.game_version, {}, input.exe_id}),
          "the commit-less exporter produces a current catalog");
    // min_launcher is launcher-recipe.json's value, written at the top level next to min_reader; left out when the build has none.
    check(doc["min_launcher"].value_or("") == std::string_view("1.336.600") && doc["min_reader"].value_or(0) == 1,
          "min_launcher carries the recipe's value beside min_reader");
    auto ungated = input;
    ungated.min_launcher = {};
    check(!BuildDocument(catalog, menus, ungated).contains("min_launcher"), "a build without min_launcher leaves the field out");
    const auto sections = doc["tabs"][0]["sections"];
    const auto rows = sections[1]["rows"];
    check(sections[0]["rows"][0]["target"].value_or("") == std::string_view("detail"), "hub link points at child");
    check(rows[0]["default"].value_or("") == std::string_view("false"), "invert bool default");
    check(rows[0]["label"].value_or("") == std::string_view("ENABLED"), "remove menu punctuation");
    check(!rows[1].as_table()->contains("native"), "no native marker survives: the rules replaced the callbacks");
    check(rows[1]["renderers"][0].value_or("") == std::string_view("native"), "carry renderer mask");
    check(rows[1]["values"][0]["auto_label"].value_or(false), "class auto flag");
    check(rows[1]["values"][1]["title"].value_or("") == std::string_view("Game's Own"), "apply text to selected value");
    check(rows[1]["values"][3]["when"].value_or("") == std::string_view("features.pcss"), "apply value rule");
    check(rows[2]["values"][0]["auto_label"].value_or(false), "numeric auto flag");
    check(rows[2]["values"][1]["id"].value_or("") == std::string_view("250.5"), "canonical numeric id");
    check(rows[3]["values"][0]["label"].value_or("") == std::string_view("STOCK"), "pre-render special zero label");
    check(rows[3]["values"][1]["label"].value_or("") == std::string_view("0.5X"), "pre-render numeric label");
    check(rows[3]["apply"].value_or("") == std::string_view("next_start"), "apply static suffix");
    check(rows[3]["states"][0]["suffix"].value_or("") == std::string_view(" (NEXT START)"), "retain the game's suffix");
    check(!rows[2]["values_from"] && !rows[2]["fallback_values"], "omit a pause-only generator and its fallback fields");
    check(!rows[4]["default"], "a variant-only list uses the selected setting's default");
    const auto variants = rows[4]["variants"];
    check(!variants[0]["values_from"] && !variants[0]["fallback_values"], "omit pause-only generator fields from variants");
    check(variants[0]["values"][0]["id"].value_or("") == std::string_view("game") &&
          variants[0]["values"][0]["when"].value_or("") == std::string_view("features.pcss"), "export conditional fallback values as static steps");
    check(variants[1]["values_from"]["generator"].value_or("") == std::string_view("render_scale.shares") &&
          variants[1]["fallback_values"][0]["id"].value_or("") == std::string_view("1"), "preserve a v1 generator and its fallback");
    for (const char* fallback : {"", "fallback_values = []"}) {
        const auto rules = std::string("[rows.PM_Range]\nvalues_from = {generator = \"local.range\", pause_only = true}\n") + fallback;
        auto invalid = input;
        invalid.rules = rules;
        bool rejected = false;
        try {
            BuildDocument(catalog, menus, invalid);
        } catch (const std::runtime_error& error) {
            rejected = std::string_view(error.what()) == "a pause-only generator needs fallback values";
        }
        check(rejected, "reject a pause-only generator with no static steps");
    }
    check(doc["tabs"][1]["sections"][0]["rows"][0]["apply"].value_or("") == std::string_view("restart"),
          "launcher-only row uses setting lifecycle");
    const auto shadow_auto = doc["settings"]["mcla_gpu_shadow_filter"]["auto"];
    check(!shadow_auto["handheld"], "there is no handheld override");
    for (const auto cls : {"low", "mid", "high"}) {
        check(shadow_auto["cells"][cls].value_or("") == std::string_view("pcss"), "legacy Auto is the same across classes");
    }
    check(doc["settings"]["mcla_gpu_rt_shadows"]["auto"]["by"].value_or("") ==
          std::string_view("rt_rung"), "RT overrides class descriptor");
    check(doc["settings"]["traffic_unspawn_dist"]["auto"]["cells"]["low"].value_or(0.0) == 300.0,
          "numeric auto cells");
    check(!doc["settings"]["mcla_gpu_vendor_denoiser"], "a catalog without the toggle stays unchanged");
    auto denoiser_catalog = catalog;
    denoiser_catalog.insert("mcla_gpu_vendor_denoiser", metadata("bool", "true"));
    const auto denoiser_doc = BuildDocument(denoiser_catalog, menus, input);
    const auto vendor = denoiser_doc["settings"]["mcla_gpu_vendor_denoiser"];
    const auto legacy = vendor["legacy_from"];
    check(vendor["default"].value_or("") == std::string_view("true"), "legacy lookup keeps the catalog default");
    check(legacy["setting"].value_or("") == std::string_view("mcla_gpu_denoiser"), "identify the saved legacy key");
    const auto* map = legacy["map"].as_table();
    check(map && map->size() == 2, "export only explicit legacy choices");
    check(legacy["map"]["rr"].value<bool>() == true, "the old NVIDIA and AMD choices both use rr and map to true");
    check(!legacy["map"]["auto"], "legacy auto leaves the default in effect");
    check(legacy["map"]["ours"].value<bool>() == false, "ours maps to false");
    constexpr std::string_view paths[]{"api.car_rt", "features.pcss", "gpu.class", "live.hdr_active"};
    const auto* facts = doc["facts_used"].as_array();
    check(facts->size() == std::size(paths), "unique fact count");
    for (size_t i = 0; i < std::size(paths); ++i) {
        check(doc["facts_used"][i].value_or("") == paths[i], "sorted parsed fact");
    }
    // The graphics presets are the game's own table (gpu/gfx_preset.h), exported where the catalog has the setting that holds the choice.
    check(!doc.contains("presets"), "no presets block where the catalog has no preset setting");
    auto with_presets = catalog;
    with_presets.insert("mcla_gpu_preset", metadata("string", "vanilla"));
    const auto preset_doc = BuildDocument(with_presets, menus, input);
    const auto presets = preset_doc["presets"];
    check(presets["setting"].value_or("") == std::string_view("mcla_gpu_preset"), "the presets name their setting");
    check(presets["order"].as_array() && presets["order"].as_array()->size() == 4 && presets["order"][0].value_or("") == std::string_view("vanilla") &&
          presets["order"][3].value_or("") == std::string_view("custom"), "four presets, VANILLA first, CUSTOM last");
    check(presets["first_start"].value_or("") == std::string_view("enhanced"), "ENHANCED is the first-start fallback");
    check(presets["first_start_by"].value_or("") == std::string_view("class_to_preset"), "first start uses the recommendation rules");
    check(presets["legacy_file_preset"].value_or("") == std::string_view("custom"),
          "a file with a covered setting and no preset starts as CUSTOM");
    const auto legacy_keys = presets["legacy_file_keys"];
    check(legacy_keys.as_array() && legacy_keys.as_array()->size() == 3 &&
          legacy_keys[0].value_or("") == std::string_view("mcla_gpu_msaa") &&
          legacy_keys[1].value_or("") == std::string_view("mcla_gpu_aa") &&
          legacy_keys[2].value_or("") == std::string_view("mcla_gpu_car_mirror_rt"),
          "old AA and RT mirror keys also trigger legacy CUSTOM");
    check(presets["items"]["vanilla"]["values"]["mcla_gpu_ao"].value_or("") == std::string_view("off") &&
          presets["items"]["enhanced"]["values"]["mcla_gpu_ao"].value_or("") == std::string_view("on") &&
          presets["items"]["enhanced_rt"]["values"]["mcla_gpu_ao"].value_or("") == std::string_view("rt"), "the values are the table's");
    check(presets["items"]["enhanced_rt"]["needs"].value_or("") == std::string_view("gpu.rt_tier != 'none'") && presets["items"]["enhanced_rt"]["needs_reason"] &&
          !presets["items"]["enhanced"]["needs"], "only the RT presets need a ray tracing tier, and say why");
    check(!presets["items"]["custom"]["values"], "CUSTOM has no values of its own");
    const auto* covers = presets["covers"].as_array();
    check(covers && covers->size() == 39, "39 covered settings");  // Contact shadows left the preset when screen-space blockers were retired.
    const auto covered = [covers](std::string_view key) {
        return covers && std::ranges::any_of(*covers, [key](const toml::node& node) {
            return node.value_or(std::string_view{}) == key;
        });
    };
    check(covered("mcla_gpu_ao"), "a saved AO setting triggers the exported legacy preset");
    constexpr std::string_view beam_default = mcla::gpu::volumetrics::kDefaultStrengthWord;
    check(covered("mcla_gpu_vol_strength") &&
          presets["items"]["vanilla"]["values"]["mcla_gpu_vol_strength"].value_or("") == beam_default &&
          presets["items"]["enhanced"]["values"]["mcla_gpu_vol_strength"].value_or("") == beam_default &&
          presets["items"]["enhanced_rt"]["values"]["mcla_gpu_vol_strength"].value_or("") == beam_default,
          "every named preset exports the default light beam strength");
    check(covered("mcla_gpu_ao_rt") && presets["items"]["vanilla"]["values"]["mcla_gpu_ao_rt"].value_or("") == std::string_view("off") &&
          presets["items"]["enhanced_rt"]["values"]["mcla_gpu_ao_rt"].value_or("") == std::string_view("both"),
          "car occlusion RT has its own concrete preset cells");
    check(!covered("mcla_gpu_msaa") && !covered("mcla_gpu_aa"), "both Display AA settings are outside presets");
    check(covered("mcla_gpu_ssr_rt") && presets["items"]["enhanced"]["values"]["mcla_gpu_ssr_rt"].value_or("") == std::string_view("off") &&
          presets["items"]["enhanced_rt"]["values"]["mcla_gpu_ssr_rt"].value_or("") == std::string_view("high"),
          "the surface-reflection fallback is explicit and independent");
    for (const auto& row : bounce_rows) {
        check(covered(row.setting), std::string(row.setting) + " is preset-covered");
        for (size_t p = 0; p < std::size(named_presets); ++p) {
            const auto cells = presets["items"][named_presets[p]]["values"];
            check(cells[row.setting].value_or(std::string_view{}) == row.preset_cells[p],
                  std::string(row.setting) + " " + std::string(named_presets[p]) + " preset cell");
        }
    }
    check(covered(pbr_setting), "PBR is preset-covered");
    for (size_t p = 0; p < std::size(named_presets); ++p) {
        const auto cells = presets["items"][named_presets[p]]["values"];
        check(cells[pbr_setting].value_or(std::string_view{}) == pbr_preset_cells[p],
              "PBR " + std::string(named_presets[p]) + " preset cell");
    }
    check(!presets["items"]["vanilla"]["values"]["fps_limit"] && !presets["items"]["vanilla"]["values"]["mcla_gpu_upscaler"], "a preset names no DISPLAY or UPSCALING setting");
    const auto rules = presets["class_to_preset"];
    check(rules.as_array() && rules.as_array()->size() == 3 &&
          rules[0]["when"].value_or("") == std::string_view("gpu.class == 'high' && gpu.rt_tier == 'strong'") &&
          rules[0]["preset"].value_or("") == std::string_view("enhanced_rt") &&
          rules[1]["when"].value_or("") == std::string_view("gpu.class == 'low'") &&
          rules[1]["preset"].value_or("") == std::string_view("vanilla") &&
          rules[2]["when"].value_or("") == std::string_view("true") &&
          rules[2]["preset"].value_or(std::string_view{}) == presets["first_start"].value_or(std::string_view{}),
          "the exported rules give the first-start preset");
    check(presets["flip"]["to"].value_or("") == std::string_view("custom") && presets["flip"]["writes"][0]["setting"].value_or("") == std::string_view("mcla_gpu_preset_from"),
          "a change of a covered row flips to CUSTOM and remembers where it started");
    bool has_tier = false;
    for (const auto& fact : *preset_doc["facts_used"].as_array()) has_tier = has_tier || fact.value_or("") == std::string_view("gpu.rt_tier");
    check(has_tier, "the recommendation's facts are in facts_used");
    check(Json(preset_doc) == Json(BuildDocument(with_presets, menus, input)), "the presets are deterministic");
    auto changed = catalog;
    changed["step"].as_table()->insert_or_assign("default", "1");
    check(SettingsHash(catalog) != SettingsHash(changed), "default contributes to hash");
    changed = catalog;
    changed["step"].as_table()->insert("allowed", toml::array{"0", "1"});
    check(SettingsHash(catalog) != SettingsHash(changed), "constraints contribute to hash");
    check(Sha256("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "empty SHA-256");
    check(Sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "short SHA-256");
    check(Sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "SHA-256 padding across blocks");

    if (argc > 1 && std::string_view(argv[1]) != "--keyboard-export") {
        const auto path = std::filesystem::path(argv[1]);
        WriteDocument(path, json);
        WriteDocument(path, again);
        std::ifstream in(path, std::ios::binary);
        check(std::string(std::istreambuf_iterator<char>(in), {}) == json, "atomic replacement preserves bytes");
    }
    std::cout << checks << " checks, " << failed << " failed\n";
    return failed != 0;
}
