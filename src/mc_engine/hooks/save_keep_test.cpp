// Checks save_keep.h without the game (exit 0 = passed):
//   cmake --build <build dir> --target larecomp_save_keep_test, then run
//   <build dir>/larecomp_save_keep_test.

#include "save_keep.h"

#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

namespace fs = std::filesystem;
using larecomp::save_keep::KeepSaveBeforeDrop;
using larecomp::save_keep::Outcome;
using larecomp::save_keep::Result;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED: %s\n", what);
}

bool Write(const fs::path& path, const std::string& bytes) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return bool(out);
}

std::string Read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int CountFolders(const fs::path& dir) {
    std::error_code ec;
    int count = 0;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code dir_ec;
        if (it->is_directory(dir_ec) && !dir_ec) ++count;
    }
    return count;
}

fs::path MakeRoot(const char* tag) {
    const fs::path temp = fs::temp_directory_path();
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int n = 0; n < 1000; ++n) {
        fs::path root = temp / (std::string("larecomp_save_keep_") + tag + "_" +
                                std::to_string(now) + "_" + std::to_string(n));
        std::error_code ec;
        if (fs::create_directory(root, ec) && !ec) return root;
    }
    return {};
}

struct Profile {
    fs::path dir;
    fs::path save;
    fs::path owned;
    fs::path records;
    fs::path backup;
};

Profile MakeProfile(const fs::path& root, const std::string& save_bytes = "save-v1",
                    const std::string& owned_bytes = "owned-v1",
                    const std::string& records_bytes = "records-v1",
                    bool with_side_files = true) {
    Profile p;
    p.dir = root / "545407F8";
    p.save = p.dir / "00000001" / "mc4.sav" / "mc4.sav";
    p.owned = p.dir / "mc4_owned_cars.bin";
    p.records = p.dir / "mc4_vehicle_records.bin";
    p.backup = p.dir / "Backups" / "00000001" / "mc4.sav" / "mc4.sav";
    Write(p.save, save_bytes);
    Write(p.backup, "older-backup");
    if (with_side_files) {
        Write(p.owned, owned_bytes);
        Write(p.records, records_bytes);
    }
    return p;
}

void TestFirstAndSameState() {
    const fs::path root = MakeRoot("first");
    if (root.empty()) {
        Check(false, "first: temp folder created");
        return;
    }
    Profile p = MakeProfile(root);
    Result r = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(r.outcome == Outcome::kCopied, "first: copy made");
    Check(r.folder.filename() == fs::path("2026-12-21"), "first: folder carries the date");
    Check(r.folder.parent_path() == p.dir / "Saved with mod cars",
          "first: folder sits beside Backups, not inside it");
    Check(Read(r.folder / "mc4.sav") == Read(p.save), "first: mc4.sav bytes equal");
    Check(Read(r.folder / "mc4_owned_cars.bin") == Read(p.owned),
          "first: owned-cars side file bytes equal");
    Check(Read(r.folder / "mc4_vehicle_records.bin") == Read(p.records),
          "first: vehicle-records side file bytes equal");
    Check(Read(p.save) == "save-v1" && Read(p.backup) == "older-backup",
          "first: source and SDK backup untouched");
    Check(CountFolders(p.dir / "Saved with mod cars") == 1, "first: one copy folder");

    Result again = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(again.outcome == Outcome::kSameState, "same state: not copied again");
    Check(again.folder == r.folder, "same state: points at the existing copy");
    Check(CountFolders(p.dir / "Saved with mod cars") == 1, "same state: still one copy");
    Result other_date = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-22");
    Check(other_date.outcome == Outcome::kSameState && other_date.folder == r.folder,
          "same state on another day: still the existing copy");

    std::error_code ec;
    fs::remove_all(root, ec);
}

void TestChangedState() {
    const fs::path root = MakeRoot("changed");
    if (root.empty()) {
        Check(false, "changed: temp folder created");
        return;
    }
    Profile p = MakeProfile(root);
    Result first = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(first.outcome == Outcome::kCopied, "changed: first copy made");

    Write(p.save, std::string("save-v2\0more", 12));
    Write(p.owned, "owned-v2");
    Result second = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(second.outcome == Outcome::kCopied, "changed state: new copy made");
    Check(second.folder != first.folder, "changed state: new folder");
    Check(second.folder.filename() == fs::path("2026-12-21-2"),
          "changed state: second copy of the day gets a suffix");
    Check(Read(first.folder / "mc4.sav") == "save-v1",
          "changed state: earlier copy not overwritten");
    Check(Read(second.folder / "mc4.sav") == Read(p.save),
          "changed state: new copy holds the new save");
    Check(Read(second.folder / "mc4_owned_cars.bin") == "owned-v2",
          "changed state: new copy holds the changed side file");
    Check(CountFolders(p.dir / "Saved with mod cars") == 2, "changed state: two copies");

    Result same_second = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(same_second.outcome == Outcome::kSameState && same_second.folder == second.folder,
          "changed state: unchanged again matches the newer copy");

    std::error_code ec;
    fs::remove_all(root, ec);
}

void TestFiveCopies() {
    const fs::path root = MakeRoot("five");
    if (root.empty()) {
        Check(false, "five: temp folder created");
        return;
    }
    Profile p = MakeProfile(root);
    for (int i = 0; i < 5; ++i) {
        Write(p.save, "save-state-" + std::to_string(i));
        Result r = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
        Check(r.outcome == Outcome::kCopied, "five: copy within limit made");
        Check(r.copies == i + 1, "five: copy count grows");
    }
    Check(CountFolders(p.dir / "Saved with mod cars") == 5, "five: five folders present");

    Result same = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(same.outcome == Outcome::kSameState, "five: matching state still recognized");

    Write(p.save, "save-state-6");
    Result limit = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(limit.outcome == Outcome::kLimit, "five: sixth state refused");
    Check(limit.copies == 5, "five: reports five copies");
    Check(CountFolders(p.dir / "Saved with mod cars") == 5, "five: still five folders");
    Check(Read(limit.folder / "2026-12-21" / "mc4.sav") == "save-state-0",
          "five: first copy untouched");

    std::error_code ec;
    fs::remove_all(root, ec);
}

void TestUnwritableFolder() {
    const fs::path root = MakeRoot("blocked");
    if (root.empty()) {
        Check(false, "blocked: temp folder created");
        return;
    }
    Profile p = MakeProfile(root);
    const fs::path base = p.dir / "Saved with mod cars";
    Write(base, "not-a-folder");
    Result r = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(r.outcome == Outcome::kFailed, "blocked: failure reported");
    Check(!r.error.empty(), "blocked: failure has a reason");
    Check(Read(base) == "not-a-folder", "blocked: existing path untouched");
    Check(Read(p.save) == "save-v1" && Read(p.owned) == "owned-v1",
          "blocked: sources untouched");
    Check(!fs::exists(base / "2026-12-21"), "blocked: no partial copy left");

    std::error_code ec;
    fs::remove_all(root, ec);
}

void TestMissingSideFiles() {
    const fs::path root = MakeRoot("solo");
    if (root.empty()) {
        Check(false, "solo: temp folder created");
        return;
    }
    Profile p = MakeProfile(root, "save-only", "", "", false);
    Result r = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(r.outcome == Outcome::kCopied, "no side files: save still copied");
    Check(Read(r.folder / "mc4.sav") == "save-only", "no side files: save bytes equal");
    Check(!fs::exists(r.folder / "mc4_owned_cars.bin") &&
              !fs::exists(r.folder / "mc4_vehicle_records.bin"),
          "no side files: absent side files not invented");
    std::error_code ec;
    fs::remove_all(root, ec);
}

void TestPrevOnlyCar() {
    const fs::path root = MakeRoot("prevonly");
    if (root.empty()) {
        Check(false, "prev-only: temp folder created");
        return;
    }
    Profile p = MakeProfile(root, "save-v1", "", "", false);
    Write(p.dir / "mc4_owned_cars.bin.prev", "car-in-prev");
    Result r = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(r.outcome == Outcome::kCopied, "prev-only: copy made");
    Check(Read(r.folder / "mc4_owned_cars.bin.prev") == "car-in-prev",
          "prev-only: the generation in .prev is kept under its own name");
    Check(!fs::exists(r.folder / "mc4_owned_cars.bin"),
          "prev-only: no main side file is invented");
    Check(Read(r.folder / "mc4.sav") == "save-v1", "prev-only: save bytes equal");
    std::error_code ec;
    fs::remove_all(root, ec);
}

void TestEverySidecarPrefix() {
    const fs::path root = MakeRoot("generations");
    if (root.empty()) {
        Check(false, "generations: temp folder created");
        return;
    }
    Profile p = MakeProfile(root, "save-v1", "", "", false);
    const char* known[] = {
        "mc4_owned_cars.bin.prev",  "mc4_owned_cars.bin.loaded",
        "mc4_owned_cars.bin.orphan2", "mc4_owned_cars.bin.tmp",
        "mc4_vehicle_records.bin",  "mc4_vehicle_records.bin.prev",
        "mc4_vehicle_records.bin.tmp", "mc4_owned_cars.bin.bak",
    };
    for (const char* name : known) Write(p.dir / name, std::string("data:") + name);
    Write(p.dir / "mc4_owned_carsX.bin", "not-a-sidecar");
    Result r = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(r.outcome == Outcome::kCopied, "generations: copy made");
    for (const char* name : known)
        Check(Read(r.folder / name) == std::string("data:") + name,
              "generations: every side-file prefix match is copied under its own name");
    Check(!fs::exists(r.folder / "mc4_owned_carsX.bin"),
          "generations: a name outside the prefixes is not copied");

    Write(p.dir / "mc4_owned_cars.bin.prev", "car-in-prev-2");
    Result changed = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(changed.outcome == Outcome::kSameState && changed.folder == r.folder,
          "generations: same save bytes keep one copy whatever the side files look like");
    Check(Read(r.folder / "mc4_owned_cars.bin.prev") ==
              std::string("data:mc4_owned_cars.bin.prev"),
          "generations: earlier copy unchanged");
    fs::remove(p.dir / "mc4_owned_cars.bin.orphan2");
    Write(p.dir / "mc4_owned_cars.bin.loaded", "pinned-between-starts");
    Result pinned = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-22");
    Check(pinned.outcome == Outcome::kSameState && pinned.folder == r.folder,
          "pinning between two starts still matches the one copy by mc4.sav");
    Check(CountFolders(p.dir / "Saved with mod cars") == 1,
          "pinning between two starts leaves one copy");
    std::error_code ec;
    fs::remove_all(root, ec);
}

void TestTwoSideFolders() {
    const fs::path root = MakeRoot("twodirs");
    if (root.empty()) {
        Check(false, "two dirs: temp folder created");
        return;
    }
    Profile p = MakeProfile(root, "save-v1", "", "", false);
    const fs::path legacy = root / "legacy";
    fs::create_directory(legacy);
    Write(legacy / "mc4_owned_cars.bin.prev", "legacy-car");
    Write(legacy / "mc4_vehicle_records.bin", "legacy-records");
    Write(p.dir / "mc4_owned_cars.bin", "resolved-main");
    Write(p.dir / "mc4_owned_cars.bin.prev", "resolved-dup");
    Result r = KeepSaveBeforeDrop(p.dir, p.save, {legacy, p.dir}, "2026-12-21");
    Check(r.outcome == Outcome::kCopied, "two dirs: copy made");
    Check(r.folder.parent_path() == p.dir / "Saved with mod cars",
          "two dirs: copy folder sits beside the save's backups");
    Check(Read(r.folder / "mc4_owned_cars.bin.prev") == "legacy-car",
          "two dirs: loader folder wins a repeated name");
    Check(Read(r.folder / "mc4_owned_cars.bin") == "resolved-main",
          "two dirs: side files from the other folder are copied too");
    Check(Read(r.folder / "mc4_vehicle_records.bin") == "legacy-records",
          "two dirs: all side files go into the one copy folder");
    Result missing = KeepSaveBeforeDrop(p.dir, p.save,
                                        {root / "no-such-legacy-folder", p.dir}, "2026-12-21");
    Check(missing.outcome == Outcome::kSameState && missing.folder == r.folder,
          "two dirs: a missing legacy folder is skipped");
    std::error_code ec;
    fs::remove_all(root, ec);
}

void TestInaccessibleSideFile() {
    const fs::path root = MakeRoot("inspect");
    if (root.empty()) {
        Check(false, "inspect: temp folder created");
        return;
    }
    Profile p = MakeProfile(root);
    std::error_code ec;
    fs::remove(p.owned, ec);
    ec.clear();
    fs::create_directory(p.owned, ec);
    Check(!ec, "inspect: side-file directory made");
    Result r = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(r.outcome == Outcome::kFailed, "inspect: inaccessible side file fails the copy");
    Check(r.error.find("mc4_owned_cars.bin") != std::string::npos,
          "inspect: warning names the side file");
    Check(!fs::exists(p.dir / "Saved with mod cars"), "inspect: no copy folder left");
    Check(Read(p.save) == "save-v1", "inspect: save untouched");
    fs::remove_all(root, ec);
}

bool MakeDirectoryLink(const fs::path& link, const fs::path& target) {
    std::error_code ec;
    fs::create_directory_symlink(target, link, ec);
    if (!ec) return true;
#if defined(_WIN32)
    const std::string cmd = "cmd.exe /d /c mklink /J \"" + link.string() + "\" \"" +
                            target.string() + "\" >nul 2>nul";
    return std::system(cmd.c_str()) == 0;
#else
    return false;
#endif
}

void TestLinks() {
    const fs::path root = MakeRoot("links");
    if (root.empty()) {
        Check(false, "links: temp folder created");
        return;
    }
    Profile p = MakeProfile(root);
    const fs::path target = root / "target";
    fs::create_directory(target);
    const fs::path base = p.dir / "Saved with mod cars";
    Check(MakeDirectoryLink(base, target), "links: base link made");
    Result refused = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(refused.outcome == Outcome::kFailed, "links: linked base folder refused");
    Check(fs::is_empty(target), "links: linked base was not followed");
    std::error_code ec;
    fs::remove(base, ec);

    const fs::path root2 = MakeRoot("linksdated");
    Profile q = MakeProfile(root2);
    const fs::path qbase = q.dir / "Saved with mod cars";
    fs::create_directory(qbase, ec);
    Check(!ec, "links: copy base made");
    const fs::path linked = qbase / "2026-12-21";
    const fs::path dated_target = root2 / "dated-target";
    Write(dated_target / "mc4.sav", "save-v1");
    Write(dated_target / "mc4_owned_cars.bin", "owned-v1");
    Write(dated_target / "mc4_vehicle_records.bin", "records-v1");
    Check(MakeDirectoryLink(linked, dated_target), "links: dated folder link made");
    Result skipped = KeepSaveBeforeDrop(q.dir, q.save, {q.dir}, "2026-12-21");
    Check(skipped.outcome == Outcome::kCopied, "links: linked dated folder skipped");
    Check(skipped.folder != linked, "links: did not report the linked folder as the copy");
    Check(skipped.folder.filename() == fs::path("2026-12-21-2"),
          "links: new folder takes the next free name");
    Check(!fs::is_symlink(fs::symlink_status(skipped.folder, ec)) && !ec,
          "links: new copy is a real folder");
    Check(Read(dated_target / "mc4.sav") == "save-v1",
          "links: linked target left as it was");
    Check(Read(skipped.folder / "mc4.sav") == "save-v1",
          "links: new copy holds the save");
    fs::remove(linked, ec);
    fs::remove_all(root, ec);
    fs::remove_all(root2, ec);
}

void TestAccentedPath() {
    const fs::path root = MakeRoot("accents");
    if (root.empty()) {
        Check(false, "accents: temp folder created");
        return;
    }
#if defined(_WIN32)
    const fs::path accented = root / L"caf\u00e9 Jo\u00e3o";
#else
    const fs::path accented = root / "caf\xc3\xa9 Jo\xc3\xa3o";
#endif
    std::error_code ec;
    fs::create_directories(accented, ec);
    Check(!ec, "accents: accented folder created");
    Profile p = MakeProfile(accented);
    Result r = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(r.outcome == Outcome::kCopied, "accents: copy made");
    Check(Read(r.folder / "mc4.sav") == "save-v1", "accents: save bytes equal");
    Check(Read(r.folder / "mc4_owned_cars.bin") == "owned-v1",
          "accents: side file bytes equal");
    Result again = KeepSaveBeforeDrop(p.dir, p.save, {p.dir}, "2026-12-21");
    Check(again.outcome == Outcome::kSameState, "accents: same state recognized");
    fs::remove_all(root, ec);
}

void TestUnloadedCareer() {
    using larecomp::save_keep::HeldFile;
    using larecomp::save_keep::KeepHeld;
    using larecomp::save_keep::ReadCareer;
    using larecomp::save_keep::UnloadedCareer;
    const fs::path root = MakeRoot("unloaded");
    const auto save_of = [](const fs::path& p) { return p / "00000001" / "mc4.sav" / "mc4.sav"; };
    const auto look = [&](UnloadedCareer& c, const fs::path& p) {
        c.Look(p, [&] {
            std::string error;
            return ReadCareer(save_of(p), {p}, error);
        });
    };
    const auto replacing = [](UnloadedCareer& c, const fs::path& p) {
        return c.Replacing(p, [&](const std::vector<HeldFile>& files) {
            return KeepHeld(p, files, "2026-01-02", "Replaced saves");
        });
    };

    {  // an empty profile: the new career's saves make no copy
        const fs::path p = root / "empty";
        fs::create_directories(p);
        UnloadedCareer c;
        look(c, p);
        Check(!replacing(c, p), "unloaded: nothing was there, nothing is kept");
        Write(save_of(p), "new career");
        look(c, p);
        Check(!replacing(c, p) && !fs::exists(p / "Replaced saves"),
              "unloaded: the new career's own save is never copied");
    }
    {  // a loaded career
        const fs::path p = root / "loaded";
        Write(save_of(p), "mine");
        UnloadedCareer c;
        look(c, p);
        c.Loaded(p);
        Check(!replacing(c, p) && !fs::exists(p / "Replaced saves"), "unloaded: a loaded career makes no copy");
    }
    {  // never loaded, and already gone from its place when the new one is serialized
        const fs::path p = root / "damaged";
        Write(save_of(p), "damaged but precious");
        Write(p / "mc4_owned_cars.bin", "cars");
        UnloadedCareer c;
        look(c, p);
        Write(save_of(p), "changed since");
        look(c, p);
        fs::remove(save_of(p));
        fs::remove(p / "mc4_owned_cars.bin");
        const auto kept = replacing(c, p);
        Check(kept && kept->outcome == Outcome::kCopied, "unloaded: kept when first replaced");
        Check(kept && Read(kept->folder / "mc4.sav") == "damaged but precious" &&
                  Read(kept->folder / "mc4_owned_cars.bin") == "cars",
              "unloaded: the files as they were at the first look");
        Check(!replacing(c, p) && CountFolders(p / "Replaced saves") == 1,
              "unloaded: once only, and no work folder left");
        UnloadedCareer next_run;
        Write(save_of(p), "damaged but precious");
        look(next_run, p);
        const auto again = replacing(next_run, p);
        Check(again && again->outcome == Outcome::kSameState && CountFolders(p / "Replaced saves") == 1,
              "unloaded: the same save is not kept twice");
    }
    {  // another profile
        const fs::path a = root / "a", b = root / "b";
        Write(save_of(a), "a's");
        Write(save_of(b), "written this run");
        UnloadedCareer c;
        look(c, a);
        Check(!replacing(c, b), "unloaded: a profile first seen at a write is left alone");
        look(c, b);
        Check(!replacing(c, b) && !fs::exists(b / "Replaced saves"), "unloaded: and stays so");
        const auto kept = replacing(c, a);
        Check(kept && Read(kept->folder / "mc4.sav") == "a's", "unloaded: each profile keeps its own");
    }
    {  // five copies there already: said once, tried again
        const fs::path p = root / "full";
        for (int i = 0; i < 5; ++i) Write(p / "Replaced saves" / std::to_string(i) / "mc4.sav", "old" + std::to_string(i));
        Write(save_of(p), "sixth");
        UnloadedCareer c;
        look(c, p);
        const auto first = replacing(c, p);
        Check(first && first->outcome == Outcome::kLimit, "unloaded: the limit of five holds");
        Check(!replacing(c, p) && CountFolders(p / "Replaced saves") == 5, "unloaded: said once");
        fs::remove_all(p / "Replaced saves" / "0");
        const auto later = replacing(c, p);
        Check(later && later->outcome == Outcome::kCopied, "unloaded: kept at a later save once there is room");
    }
    {  // the folder cannot be made
        const fs::path p = root / "blocked";
        Write(save_of(p), "mine");
        Write(p / "Replaced saves", "a file in the way");
        UnloadedCareer c;
        look(c, p);
        const auto failed = replacing(c, p);
        Check(failed && failed->outcome == Outcome::kFailed, "unloaded: a failed copy is reported, not thrown");
        Check(!replacing(c, p), "unloaded: and reported once");
    }
    std::error_code ec;
    fs::remove_all(root, ec);
}

}  // namespace

int main() {
    TestFirstAndSameState();
    TestChangedState();
    TestFiveCopies();
    TestUnwritableFolder();
    TestMissingSideFiles();
    TestPrevOnlyCar();
    TestEverySidecarPrefix();
    TestTwoSideFolders();
    TestInaccessibleSideFile();
    TestLinks();
    TestAccentedPath();
    TestUnloadedCareer();
    std::printf("save_keep_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
