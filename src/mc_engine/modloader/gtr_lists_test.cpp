// Check of gtr_lists.h, no game needed: the restored car goes into the roster and
// into a performance sample list the game really opens. The lists here are made
// up; only their file names are the game's.
#include "gtr_lists.h"

#include <cstdio>
#include <map>
#include <string>

namespace {

using mc::modloader::gtr::Bytes;
using mc::modloader::gtr::ListFile;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAILED: %s\n", what);
    }
}

Bytes B(const std::string& text) { return Bytes(text.begin(), text.end()); }
std::string S(const Bytes& data) { return std::string(data.begin(), data.end()); }

const char kRoster[] = "Vehicle\r\n{\r\n\tName\t\tvp_other_car\r\n}\r\n";
const char kBase[] =
    "sample\r\n{\r\n\tname vp_other_car\r\n\tmod 0\r\n\tperformance 0.30\r\n\tspeed 0.20\r\n}\r\n";
const char kUnnumbered[] =
    "sample\r\n{\r\n\tname vp_other_car\r\n\tmod 0\r\n\tperformance 0.31\r\n\tspeed 0.21\r\n}\r\n";
const char kEntry[] = "Vehicle\r\n{\r\n\tName\t\tvp_new_car\r\n}\r\n";
const char kSamples[] =
    "sample\r\n{\r\n\tname vp_new_car\r\n\tmod 0\r\n\tperformance 0.42\r\n\tspeed 0.52\r\n}\r\n";

using Archive = std::map<std::string, Bytes>;

mc::modloader::gtr::ReadList ReaderOf(const Archive& archive) {
    return [&archive](const std::string& path, Bytes& out) {
        const auto found = archive.find(path);
        if (found == archive.end()) return false;
        out = found->second;
        return true;
    };
}

Archive Stock() {
    return {{"tune/vehicle/vehicle.lst", B(kRoster)},
            {"tune/vehicle/car_performance_sample.lst", B(kUnnumbered)},
            {"tune/vehicle/car_performance_sample_0.lst", B(kBase)},
            {"tune/vehicle/car_performance_sample_1.lst", B("sample\r\n{\r\n\tname vpd_x\r\n}\r\n")}};
}

const ListFile* Find(const std::vector<ListFile>& files, const std::string& path) {
    for (const ListFile& file : files)
        if (file.path == path) return &file;
    return nullptr;
}

}  // namespace

int main() {
    namespace gtr = mc::modloader::gtr;

    // Which sample lists the game opens: _0 to _4, and not the unnumbered copy.
    Check(gtr::IsReadSampleList("tune/vehicle/car_performance_sample_0.lst"), "_0 is read");
    Check(gtr::IsReadSampleList("tune/vehicle/car_performance_sample_4.lst"), "_4 is read");
    Check(gtr::IsReadSampleList("Tune/Vehicle/CAR_PERFORMANCE_SAMPLE_2.lst"), "case does not matter");
    Check(!gtr::IsReadSampleList("tune/vehicle/car_performance_sample_5.lst"), "_5 is not read");
    Check(!gtr::IsReadSampleList("tune/vehicle/car_performance_sample_10.lst"), "_10 is not read");
    Check(!gtr::IsReadSampleList("tune/vehicle/car_performance_sample.lst"),
          "the unnumbered copy is not read");
    Check(!gtr::IsReadSampleList("tune/vehicle/vehicle.lst"), "the roster is not a sample list");
    Check(gtr::IsReadSampleList(gtr::kSamplesPath), "the list the GT-R's samples go in is read");

    // The shipped lists: both get the car, the samples in a list the game opens.
    {
        const Archive stock = Stock();
        std::vector<ListFile> out;
        std::string failed;
        const bool ok = gtr::AddToLists(ReaderOf(stock), "vp_new_car", kEntry, kSamples, out, failed);
        Check(ok && out.size() == 2, "stock: two lists change");
        const ListFile* roster = Find(out, gtr::kRosterPath);
        Check(roster && S(roster->data) == std::string(kRoster) + kEntry,
              "stock: the roster has the entry after its own");
        const ListFile* samples = Find(out, gtr::kSamplesPath);
        Check(samples && S(samples->data) == std::string(kBase) + kSamples,
              "stock: the base cars' samples are kept and the car's follow");
        bool every_sample_list_is_read = true;
        for (const ListFile& file : out)
            if (file.path != gtr::kRosterPath && !gtr::IsReadSampleList(file.path))
                every_sample_list_is_read = false;
        Check(every_sample_list_is_read, "stock: no file is made that the game never opens");
        Check(!Find(out, "tune/vehicle/car_performance_sample.lst"),
              "stock: the unnumbered copy is left alone");
        Check(stock.at("tune/vehicle/car_performance_sample_0.lst") == B(kBase),
              "stock: the reader's copy is not changed");
    }

    // A mod's or a content package's copy is the one built on.
    {
        Archive mod = Stock();
        mod["tune/vehicle/car_performance_sample_0.lst"] = B("sample\r\n{\r\n\tname vp_mod\r\n}\r\n");
        std::vector<ListFile> out;
        std::string failed;
        Check(gtr::AddToLists(ReaderOf(mod), "vp_new_car", kEntry, kSamples, out, failed),
              "mod copy: built");
        const ListFile* samples = Find(out, gtr::kSamplesPath);
        Check(samples && S(samples->data) == std::string("sample\r\n{\r\n\tname vp_mod\r\n}\r\n") +
                                                kSamples,
              "mod copy: built on the mod's list");
    }

    // A list that already names the car is left as it is (any case), the other
    // one still gets its entry.
    {
        Archive named = Stock();
        named["tune/vehicle/car_performance_sample_0.lst"] =
            B(std::string(kBase) + "sample\r\n{\r\n\tname VP_NEW_CAR\r\n}\r\n");
        std::vector<ListFile> out;
        std::string failed;
        Check(gtr::AddToLists(ReaderOf(named), "vp_new_car", kEntry, kSamples, out, failed) &&
                  out.size() == 1 && out[0].path == gtr::kRosterPath,
              "named: only the roster changes");
    }

    // A mod's numbered list has the car: the game reads that one too, so the
    // roster stays as it is. A car that only borrows its name does not count.
    {
        Archive numbered = Stock();
        numbered["tune/vehicle/vehicle0001.lst"] = B("Vehicle\r\n{\r\n\tName\tVP_New_Car\r\n}\r\n");
        std::vector<ListFile> out;
        std::string failed;
        Check(gtr::AddToLists(ReaderOf(numbered), "vp_new_car", kEntry, kSamples, out, failed) &&
                  out.size() == 1 && out[0].path == gtr::kSamplesPath,
              "numbered: only the samples change");
        numbered["tune/vehicle/vehicle0001.lst"] =
            B("Vehicle\r\n{\r\n\tName\tvp_x\r\n\tPoliceDesc\tvp_new_car\r\n}\r\n");
        out.clear();
        Check(gtr::AddToLists(ReaderOf(numbered), "vp_new_car", kEntry, kSamples, out, failed) &&
                  out.size() == 2, "numbered: a borrowed police description is not the car");
    }

    // Padding and a missing line end.
    {
        Bytes text = B("a\r\nb");
        text.insert(text.end(), 4, 0);
        Check(gtr::AppendEntry(text, "vp_new_car", "c\r\n") && S(text) == "a\r\nb\r\nc\r\n",
              "append: padding dropped, line ended");
        Bytes empty;
        Check(gtr::AppendEntry(empty, "vp_new_car", "c\r\n") && S(empty) == "c\r\n",
              "append: an empty list");
        Bytes same = B("x vp_new_car y");
        Check(!gtr::AppendEntry(same, "VP_New_Car", "c") && S(same) == "x vp_new_car y",
              "append: a named car is not added twice");
    }

    // A list that cannot be read stops it, and says which.
    {
        Archive no_samples = Stock();
        no_samples.erase("tune/vehicle/car_performance_sample_0.lst");
        std::vector<ListFile> out;
        std::string failed;
        Check(!gtr::AddToLists(ReaderOf(no_samples), "vp_new_car", kEntry, kSamples, out, failed) &&
                  failed == gtr::kSamplesPath,
              "unreadable samples: refused, named");
        Archive no_roster = Stock();
        no_roster.erase("tune/vehicle/vehicle.lst");
        out.clear();
        Check(!gtr::AddToLists(ReaderOf(no_roster), "vp_new_car", kEntry, kSamples, out, failed) &&
                  failed == gtr::kRosterPath,
              "unreadable roster: refused, named");
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
