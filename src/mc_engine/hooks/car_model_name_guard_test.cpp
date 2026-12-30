// car_model_name_guard.h without the game: a made-up car model and its name, destroyed the way the game does it, with and
// without a stray write on the name pointer.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

#include "car_model_name_guard.h"

namespace {

using namespace mcla::hooks::car_model;

constexpr uint32_t kModel = 0x40004010, kString = 0x40008020, kStray = 0x006AF609;

int g_failures = 0;
int g_reports = 0;
Damage g_last;

void Expect(bool good, const char* what) {
    if (good) return;
    std::printf("FAILED: %s\n", what);
    ++g_failures;
}

struct Guest {
    std::map<uint32_t, uint8_t> bytes;
    std::set<uint32_t> blocks;  // what the heap has handed out

    uint8_t Read8(uint32_t a) const {
        const auto it = bytes.find(a);
        return it == bytes.end() ? 0 : it->second;
    }
    uint32_t Read32(uint32_t a) const {
        return uint32_t(Read8(a)) << 24 | uint32_t(Read8(a + 1)) << 16 | uint32_t(Read8(a + 2)) << 8 | Read8(a + 3);
    }
    void Write32(uint32_t a, uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes[a + i] = uint8_t(v >> (24 - 8 * i));
    }
    void Text(uint32_t a, const char* s) {
        for (size_t i = 0; i <= std::strlen(s); ++i) bytes[a + uint32_t(i)] = uint8_t(s[i]);
    }
    void Build() {
        blocks = {kString};
        Text(kString, "vp_made_up_01");
        Write32(kModel, kVtable);
        Write32(kModel + kName, kString);
    }
    // The destructor's free of the name. False is the game's "no heap owns it" (or a block freed already), which closed it.
    bool Destroy() {
        const uint32_t name = Read32(kModel + kName);
        return name == 0 || blocks.erase(name) == 1;
    }
};

void Note(const Damage& damage) {
    ++g_reports;
    g_last = damage;
}

// Builds a model, lets `harm` at it and destroys it. Returns whether the game's free was content.
template <class Harm>
bool Run(Guest& guest, Harm&& harm) {
    Names names;
    g_reports = 0;
    guest.Build();
    names.Built(guest, kModel);
    harm(guest, names);
    names.Destroying(guest, kModel, Note);
    return guest.Destroy();
}

}  // namespace

int main() {
    {
        Guest guest;
        Expect(Run(guest, [](Guest&, Names&) {}), "a whole model is destroyed");
        Expect(g_reports == 0 && guest.blocks.empty(), "a whole model: nothing reported, its name freed");
    }
    {
        Guest guest;
        Expect(Run(guest, [](Guest& g, Names&) { g.Write32(kModel + kName, kStray); }), "a stray word in the pointer does not reach the free");
        Expect(g_reports == 1 && g_last.found == kStray && g_last.built_with == kString && g_last.put_back, "it is reported");
        Expect(guest.blocks.empty(), "the name it was built with is freed, not leaked");
    }
    {
        // Seen in play, before the car is retired: repaired once, then quiet.
        Guest guest;
        Expect(Run(guest,
                   [](Guest& g, Names& names) {
                       g.Write32(kModel + kName, kStray);
                       Expect(names.CheckAll(g, Note) == 1 && g.Read32(kModel + kName) == kString, "the look in play puts it back");
                       Expect(names.CheckAll(g, Note) == 0, "and finds nothing the next time");
                   }),
               "a model repaired in play is destroyed");
        Expect(g_reports == 1, "reported once");
    }
    {
        // The name's block was freed and its first word taken by the free list: putting the pointer back would free twice.
        Guest guest;
        Expect(Run(guest,
                   [](Guest& g, Names&) {
                       g.blocks.clear();
                       g.Write32(kString, 0);
                       g.Write32(kModel + kName, kStray);
                   }),
               "a freed name is not freed again");
        Expect(g_reports == 1 && !g_last.put_back && guest.Read32(kModel + kName) == 0, "the model is left without a name");
    }
    {
        // The memory is no car model any more: left alone.
        Guest guest;
        Run(guest, [](Guest& g, Names& names) {
            g.Write32(kModel, 0x82000000);
            g.Write32(kModel + kName, kStray);
            Expect(names.CheckAll(g, Note) == 0 && g.Read32(kModel + kName) == kStray, "another object's memory is not written");
        });
        Expect(g_reports == 0, "nothing reported for another object");
    }
    {
        // A destroyed model is forgotten.
        Guest guest;
        Names names;
        g_reports = 0;
        guest.Build();
        names.Built(guest, kModel);
        names.Destroying(guest, kModel, Note);
        guest.Write32(kModel + kName, kStray);
        Expect(names.CheckAll(guest, Note) == 0 && g_reports == 0, "a destroyed model is not looked at again");
    }
    if (g_failures) return 1;
    std::printf("PASS\n");
    return 0;
}
