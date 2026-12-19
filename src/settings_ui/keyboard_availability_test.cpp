#include "keyboard_availability.h"
#include "catalog_publication.h"
#include "catalog_file_lock.h"
#include "../../documentation/contract/cpp/mini_json.h"

#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using larecomp::settings_ui::PatchKeyboardAvailability;
using larecomp::minijson::Json;
static int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
    const auto names = larecomp::bindings::key_names();
    const auto available = larecomp::settings_ui::CollectKeyboardAvailability(
        names, [](int id) { return id != 'A' && id != 13; }, [](int id) { return id == 0x72 || id == 13; });
    CHECK((available.unsupported == std::vector<std::string>{"A", "Return"}));
    CHECK((available.reserved == std::vector<std::string>{"F3", "Return"}));
    const std::string original = R"({"settings":{"large":9223372036854775807,"unsupported_keys_known":false},"keyboard_bindings":{"version":1,"unsupported_keys_known":false,"unsupported_keys":[],"reserved_keys":[],"reserved_bindings":[]},"tail":"x\\\"y"})";
    const std::vector<std::string> unsupported{"F24", "Odd\"Key"};
    const std::vector<std::string> reserved{"F3", "Backtick"};
    const std::vector<larecomp::settings_ui::ReservedBinding> binds{
        {"ui.bind.console", "Ctrl+F3", "F1", "title"}, {"ui.bind.other", "Odd\"Key", "F2", "file"}};
    const auto updated = PatchKeyboardAvailability(original, unsupported, reserved, binds);
    CHECK(updated.has_value());
    Json doc;
    CHECK(larecomp::minijson::Parse(*updated, &doc));
    const auto* keyboard = doc.Find("keyboard_bindings");
    CHECK(keyboard && keyboard->BoolOr("unsupported_keys_known", false));
    const auto* bad = keyboard->Find("unsupported_keys");
    const auto* shortcuts = keyboard->Find("reserved_keys");
    CHECK(bad && bad->IsArray() && bad->a.size() == 2 && bad->a[0].s == "F24" && bad->a[1].s == "Odd\"Key");
    CHECK(shortcuts && shortcuts->IsArray() && shortcuts->a.size() == 2 && shortcuts->a[0].s == "F3");
    const auto* saved_binds = keyboard->Find("reserved_bindings");
    CHECK(saved_binds && saved_binds->IsArray() && saved_binds->a.size() == 2 &&
          saved_binds->a[0].StringOr("setting", "") == "ui.bind.console" &&
          saved_binds->a[1].StringOr("value", "") == "Odd\"Key" &&
          saved_binds->a[0].StringOr("default", "") == "F1" &&
          saved_binds->a[0].StringOr("layer", "") == "title" &&
          saved_binds->a[1].StringOr("layer", "") == "file");
    const std::string extra = R"({"settings":{"sdk_overlay":{"full":"ui.bind.late"}},"keyboard_bindings":{"unsupported_keys_known":false,"unsupported_keys":[],"reserved_keys":[],"reserved_bindings":[]}})";
    CHECK(!PatchKeyboardAvailability(extra, {}, {}, binds));
    auto all = binds;
    all.push_back({"ui.bind.late", "F9", "F9", "default"});
    CHECK(PatchKeyboardAvailability(extra, {}, {}, all));
    CHECK(updated->find("9223372036854775807") != std::string::npos);
    CHECK(!doc.Find("settings")->BoolOr("unsupported_keys_known", true));
    const auto again = PatchKeyboardAvailability(*updated, unsupported, reserved, binds);
    CHECK(again && *again == *updated);
    const auto cleared = PatchKeyboardAvailability(*updated, {}, {});
    CHECK(cleared && larecomp::minijson::Parse(*cleared, &doc));
    CHECK(doc.Path("keyboard_bindings.unsupported_keys")->a.empty());
    CHECK(doc.Path("keyboard_bindings.reserved_bindings")->a.empty());
    CHECK(!PatchKeyboardAvailability("{}", {}, {}));
    CHECK(!PatchKeyboardAvailability(R"({"keyboard_bindings":{"unsupported_keys_known":false,"unsupported_keys":[]}})", {}, {}));
    CHECK(!PatchKeyboardAvailability(R"({"keyboard_bindings":{"unsupported_keys_known":false,"unsupported_keys":"oops","reserved_keys":[]}})", {}, {}));
    CHECK(!PatchKeyboardAvailability(R"({"keyboard_bindings":{"unsupported_keys_known":false,"unsupported_keys":[],"reserved_keys":[],"reserved_keys":[],"reserved_bindings":[]}})", {}, {}));
    CHECK(!PatchKeyboardAvailability("{broken", {}, {}));
    {
        using namespace larecomp::settings_ui;
        const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto path = std::filesystem::current_path() / ("catalog-lock-test-" + std::to_string(id));
        {
            CatalogFileLock first(path);
            CHECK(first.acquired());
            CatalogFileLock competing(path);
            CHECK(!competing.acquired());
            CHECK(competing.busy() && !competing.unavailable());
        }
        {
            CatalogFileLock after(path);
            CHECK(after.acquired());
        }
        auto lock_file = path;
        lock_file += ".lock";
        CHECK(std::filesystem::remove(lock_file));
        CatalogFileLock missing(path / "missing" / "catalog");
        CHECK(!missing.acquired() && missing.unavailable() && !missing.busy());
        bool dumped = false;
        WithCatalogDumpLock(path / "missing" / "catalog", [&] { dumped = true; });
        CHECK(dumped);
        {
            CatalogFileLock held(path);
            CHECK(held.acquired());
            dumped = false;
            try { WithCatalogDumpLock(path, [&] { dumped = true; }); }
            catch (const std::runtime_error&) {}
            CHECK(!dumped);
        }
        std::filesystem::remove(lock_file);
    }
    {
        using namespace larecomp::settings_ui;
        PublicationSchedule schedule;
        CatalogStamp stamp{true, 42, 10};
        auto changed = available;
        CHECK(schedule.should_publish(available, stamp, 0));
        schedule.finished(false, stamp, 0);
        CHECK(!schedule.should_publish(available, stamp, 1));
        CHECK(schedule.should_publish(available, stamp, 2));
        schedule.finished(false, stamp, 2);
        CHECK(!schedule.should_publish(available, stamp, 5));
        CHECK(schedule.should_publish(available, stamp, 6));
        schedule.finished(false, stamp, 6);
        CHECK(!schedule.should_publish(available, stamp, 100));
        changed.reserved.push_back("F4");
        CHECK(schedule.should_publish(changed, stamp, 100));
        CatalogStamp after{true, 43, 12};
        schedule.finished(true, after, 100);
        CHECK(!schedule.should_publish(changed, after, 102));
        CHECK(schedule.should_publish(changed, stamp, 102));
    }
    {
        using namespace larecomp::settings_ui;
        const std::string catalog = R"({"schema":"larecomp.settings-ui","schema_version":1,"min_reader":1,"expr_version":1,"settings":{},"tabs":[],"generated":{"game_version":"v","commit":"c","exe_id":"e"},"keyboard_bindings":{"unsupported_keys_known":false,"unsupported_keys":[],"reserved_keys":[],"reserved_bindings":[]}})";
        std::string file = catalog;
        int reads = 0, writes = 0;
        auto read = [&]() -> std::optional<std::string> { ++reads; return file; };
        auto write = [&](const std::string& bytes) { ++writes; file = bytes; };
        CHECK(PublishCatalogAvailability({"v", "c", "e"}, available, read, write));
        CHECK(writes == 1 && file.find("\"unsupported_keys_known\":true") != std::string::npos);
        reads = writes = 0;
        file = catalog;
        auto changed_read = [&]() -> std::optional<std::string> {
            if (++reads == 2) file += " ";
            return file;
        };
        CHECK(!PublishCatalogAvailability({"v", "c", "e"}, available, changed_read, write));
        CHECK(writes == 0 && file == catalog + " ");
        CHECK(!PublishCatalogAvailability({"other", "c", "e"}, available, read, write));
    }
    {
        using namespace larecomp::settings_ui;
        const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto path = std::filesystem::current_path() / ("catalog-stamp-test-" + std::to_string(id));
        const std::string catalog = R"({"schema":"larecomp.settings-ui","schema_version":1,"min_reader":1,"expr_version":1,"settings":{},"tabs":[],"generated":{"game_version":"v","commit":"c","exe_id":"e"},"keyboard_bindings":{"unsupported_keys_known":false,"unsupported_keys":[],"reserved_keys":[],"reserved_bindings":[]}})";
        const auto write = [&](const std::string& bytes) {
            auto temporary = path;
            temporary += ".tmp";
            std::ofstream(temporary, std::ios::binary) << bytes;
#ifdef _WIN32
            if (std::filesystem::exists(path)) CHECK(ReplaceFileW(path.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr));
            else CHECK(MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING));
#else
            std::filesystem::rename(temporary, path);
#endif
        };
        const auto read = [&]() -> std::optional<std::string> {
            std::ifstream file(path, std::ios::binary);
            if (!file) return std::nullopt;
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        write(catalog);
        const auto published = PublishCatalogLocked(path, {"v", "c", "e"}, available, read, write, [&] {
            CatalogFileLock second_writer(path);
            CHECK(second_writer.acquired());
            std::ofstream(path, std::ios::binary | std::ios::app) << " ";
        });
        CHECK(published.has_value());
        PublicationSchedule schedule;
        schedule.should_publish(available, {}, 0);
        schedule.finished(true, *published, 0);
        CHECK(schedule.should_publish(available, ReadCatalogStamp(path), 1));
        std::filesystem::remove(path);
        auto lock_path = path;
        lock_path += ".lock";
        std::filesystem::remove(lock_path);
    }
    {
        using namespace larecomp::settings_ui;
        const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto path = std::filesystem::current_path() / ("catalog-start-test-" + std::to_string(id));
        const std::string known = R"({"schema":"larecomp.settings-ui","schema_version":1,"min_reader":1,"expr_version":1,"settings":{},"tabs":[],"generated":{"game_version":"v","commit":"c","exe_id":"e"},"keyboard_bindings":{"unsupported_keys_known":true,"unsupported_keys":["A"],"reserved_keys":[],"reserved_bindings":[]}})";
        const auto write = [&](const std::string& bytes) { std::ofstream(path, std::ios::binary) << bytes; };
        const auto read = [&] {
            std::ifstream file(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        const auto reset = [&] {
            return RefreshCatalogForGame(path, "v", "c", [] { return std::string("e"); },
                                         [&](const CatalogIdentity&) { CHECK(false); }, write);
        };
        write(known);
        CHECK(!reset());
        CHECK(read().find("\"unsupported_keys_known\":false") != std::string::npos);
        write(known);
        try {
            RefreshCatalogForGame(path, "v", "c", []() -> std::string { throw std::runtime_error("id"); },
                                  [&](const CatalogIdentity&) { CHECK(false); }, write);
            CHECK(false);
        } catch (const std::runtime_error&) {}
        CHECK(read() == known);
        write(known);
        try {
            RefreshCatalogForGame(path, "v", "c", [] { return std::string("different"); },
                                  [&](const CatalogIdentity&) { throw std::runtime_error("export"); }, write);
            CHECK(false);
        } catch (const std::runtime_error&) {}
        CHECK(read() == known);
        write(known);
        try {
            RefreshCatalogForGame(path, "v", "c", [] { return std::string("e"); },
                                  [&](const CatalogIdentity&) { CHECK(false); },
                                  [](const std::string&) { throw std::runtime_error("write"); });
            CHECK(false);
        } catch (const std::runtime_error&) {}
        CHECK(read() == known);
        auto lock_path = path;
        lock_path += ".lock";
        std::filesystem::remove(lock_path);
        std::filesystem::create_directory(lock_path);
        write(known);
        CHECK(!reset());
        CHECK(read().find("\"unsupported_keys_known\":false") != std::string::npos);
        std::filesystem::remove(lock_path);
        std::filesystem::remove(path);
    }
    std::printf("%d keyboard availability checks passed\n", checks);
}
