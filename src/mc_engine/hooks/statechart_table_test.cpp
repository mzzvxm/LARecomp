// Check of statechart_table.h, no game needed. A made-up guest memory holds the loader's
// table the way the game makes it (20,000 bytes from a heap that keeps a 16-byte header
// before every block and the next block right behind), and the loader's store of one
// pointer per state is replayed with and without EnsureRoom. Nothing here is the game's or a
// mod's content.
#include "statechart_table.h"

#include <cstdio>
#include <initializer_list>
#include <vector>

namespace {

using namespace mc::statechart;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAILED: %s\n", what);
    }
}

constexpr uint32_t kHeaderMagic = 0x48454144;  // "HEAD"

// The game's heap, read from its free routine (sub_821C22D0, sysMemSimpleAllocator::Free): 16 bytes
// before every block, the block's size at +4, its flags at +12, and 0x10 in the flags = in use. The
// fake heap below writes its headers with these numbers, not with the constants under test, so a
// wrong constant in statechart_table.h fails here instead of being mirrored.
constexpr uint32_t kGameHeaderBytes = 16;
constexpr uint32_t kGameHeaderSizeAt = 4;
constexpr uint32_t kGameHeaderFlagsAt = 12;
constexpr uint32_t kGameInUseFlag = 0x10;
static_assert(kHeapHeaderBytes == kGameHeaderBytes && kHeapHeaderSize == kGameHeaderSizeAt &&
                  kHeapHeaderFlags == kGameHeaderFlagsAt && kHeapInUse == kGameInUseFlag,
              "the header layout in statechart_table.h is the game's heap layout");

// The class factory's "UIMenu" branch (sub_82222080) asks the heap for 56 bytes.
constexpr uint32_t kGameMenuObjectBytes = 56;
static_assert(kMenuStateBytes == kGameMenuObjectBytes, "the menu's state object is the size the game's factory makes");

// Big-endian words, a bump heap with the game's header layout, and a switch to make the
// heap refuse.
class FakeMemory {
public:
    explicit FakeMemory(uint32_t bytes = 8u << 20) : bytes_(bytes, 0) {}

    uint32_t Read32(uint32_t at) const {
        if (at + 4 > bytes_.size()) return 0;
        return (uint32_t(bytes_[at]) << 24) | (uint32_t(bytes_[at + 1]) << 16) |
               (uint32_t(bytes_[at + 2]) << 8) | bytes_[at + 3];
    }
    void Write32(uint32_t at, uint32_t value) {
        if (at + 4 > bytes_.size()) {
            ++wild_writes_;
            return;
        }
        for (int i = 0; i < 4; ++i) bytes_[at + i] = uint8_t(value >> (24 - 8 * i));
    }
    uint32_t Allocate(uint32_t size) {
        ++allocations_;
        if (refuse_ || size > refuse_above_ || next_ + kGameHeaderBytes + size + 64 > bytes_.size()) return 0;
        const uint32_t header = next_;
        Write32(header, kHeaderMagic);  // the word the heap keeps first in a header
        Write32(header + kGameHeaderSizeAt, size);
        Write32(header + kGameHeaderFlagsAt, kGameInUseFlag | 0x2);
        next_ += kGameHeaderBytes + size;
        return header + kGameHeaderBytes;
    }
    void Copy(uint32_t to, uint32_t from, uint32_t size) {
        for (uint32_t i = 0; i < size; ++i) bytes_[to + i] = bytes_[from + i];
    }

    void Refuse(bool refuse) { refuse_ = refuse; }
    void RefuseAbove(uint32_t size) { refuse_above_ = size; }  // a heap with room for small blocks only
    uint32_t allocations() const { return allocations_; }
    uint32_t wild_writes() const { return wild_writes_; }

private:
    std::vector<uint8_t> bytes_;
    uint32_t next_ = 0x10000;  // the heap; the engine lives below it
    bool refuse_ = false;
    uint32_t refuse_above_ = 0xFFFFFFFFu;
    uint32_t allocations_ = 0;
    uint32_t wild_writes_ = 0;
};

// What MakeMenuState asks of the game besides memory: give a block back to the heap (the flags
// word of its header goes to "not in use", as the game's free does), and make the UIMenu object.
class FakeGuest : public FakeMemory {
public:
    static constexpr uint32_t kMenuVtable = 0x4D454E55;  // "MENU"

    uint32_t Allocate(uint32_t size) {
        const uint32_t block = FakeMemory::Allocate(size);
        if (block && size == kMenuStateBytes) objects_.push_back(block);
        log_.push_back(size);
        return block;
    }
    void Free(uint32_t block) {
        const uint32_t flags_at = block - kGameHeaderBytes + kGameHeaderFlagsAt;
        if (!(Read32(flags_at) & kGameInUseFlag)) ++bad_frees_;
        Write32(flags_at, 0);
        log_.push_back(0xF4EE0000u | (block & 0xFFFF));
    }
    void ConstructMenuState(uint32_t state) {
        ++constructed_;
        Write32(state, kMenuVtable);
        log_.push_back(0xC0DE0000u);
    }

    // Menu objects the heap still holds in use: made, and not given back.
    uint32_t LiveObjects() const {
        uint32_t live = 0;
        for (uint32_t block : objects_)
            if (Read32(block - kGameHeaderBytes + kGameHeaderFlagsAt) & kGameInUseFlag) ++live;
        return live;
    }
    uint32_t made() const { return uint32_t(objects_.size()); }
    uint32_t constructed() const { return constructed_; }
    uint32_t bad_frees() const { return bad_frees_; }
    uint32_t last_object() const { return objects_.empty() ? 0 : objects_.back(); }
    // Every call the game was asked for, in order: a block size, 0xC0DE0000 for a construction,
    // 0xF4EE0000 | the block's low 16 bits for a free.
    const std::vector<uint32_t>& log() const { return log_; }

private:
    std::vector<uint32_t> objects_;
    std::vector<uint32_t> log_;
    uint32_t constructed_ = 0;
    uint32_t bad_frees_ = 0;
};

constexpr uint32_t kEngine = 0x1000;
constexpr uint32_t kNeighborSize = 64;

// One load of a statechart: the table the game makes, the block its heap hands out next,
// and the loader's store of one pointer per state.
struct Load {
    FakeGuest memory;
    uint32_t neighbor = 0;
    uint32_t first_table = 0;
    uint32_t grown = 0;  // moves of the table
    uint32_t last_bytes = 0;
    bool refused = false;

    void Run(uint32_t states, bool guarded) {
        first_table = memory.Allocate(kGameTableBytes);
        neighbor = memory.Allocate(kNeighborSize);  // whatever the game allocates next
        for (uint32_t i = 0; i < kNeighborSize; i += 4) memory.Write32(neighbor + i, 0x4E454947);  // "NEIG"
        memory.Write32(kEngine + kEngineTable, first_table);
        memory.Write32(kEngine + kEngineCount, 0);
        for (uint32_t n = 0; n < states; ++n) {
            if (guarded) {
                uint32_t bytes = 0;
                const Room room = EnsureRoom(memory, kEngine, &bytes);
                if (room == Room::kGrown) {
                    ++grown;
                    last_bytes = bytes;
                } else if (room == Room::kNoMemory) {
                    refused = true;
                    return;
                }
            }
            // sub_8268D578: table[count] = the new state, count + 1.
            const uint32_t count = memory.Read32(kEngine + kEngineCount);
            memory.Write32(memory.Read32(kEngine + kEngineTable) + count * 4, 0x5A000000 + n);
            memory.Write32(kEngine + kEngineCount, count + 1);
        }
    }
    bool NeighborIntact() const {
        const uint32_t header = neighbor - kGameHeaderBytes;
        if (memory.Read32(header) != kHeaderMagic) return false;
        if (memory.Read32(header + kGameHeaderSizeAt) != kNeighborSize) return false;
        if (!(memory.Read32(header + kGameHeaderFlagsAt) & kGameInUseFlag)) return false;
        for (uint32_t i = 0; i < kNeighborSize; i += 4)
            if (memory.Read32(neighbor + i) != 0x4E454947) return false;
        return true;
    }
    bool AllStatesThere(uint32_t states) const {
        const uint32_t table = memory.Read32(kEngine + kEngineTable);
        for (uint32_t n = 0; n < states; ++n)
            if (memory.Read32(table + n * 4) != 0x5A000000 + n) return false;
        return memory.Read32(kEngine + kEngineCount) == states;
    }
};

void TableGrowsOnlyWhenFull() {
    for (uint32_t states : {1u, 4999u, 5000u}) {
        Load load;
        load.Run(states, true);
        Check(load.grown == 0, "a statechart the game's table holds is left alone");
        Check(load.memory.Read32(kEngine + kEngineTable) == load.first_table, "the table stays where the game put it");
        Check(load.NeighborIntact() && load.AllStatesThere(states), "no state lost and no neighbor touched");
    }
}

void TheGameAloneOverrunsItsTable() {
    Load load;
    load.Run(5001, false);  // what the game does itself, with the 5,001st state
    Check(!load.NeighborIntact(), "the game's loader writes past a 20,000-byte table at its 5,001st state");
}

void TableGrowsPastTheGamesLimit() {
    Load load;
    load.Run(5001, true);
    Check(load.grown == 1 && load.last_bytes == 2 * kGameTableBytes, "one more state moves the table to twice the size");
    Check(load.memory.Read32(kEngine + kEngineTable) != load.first_table, "the engine points at the new block");
    Check(load.NeighborIntact(), "the block behind the old table is untouched");
    Check(load.AllStatesThere(5001), "the first 5,000 states were carried over and the new one stored");
    Check(load.memory.wild_writes() == 0, "no write left the memory");
}

void ModSizedStatechart() {
    // The game's own list rows (4,880 states) and a mod's 3 brands of 70 wheels (71 states each).
    const uint32_t states = 4880 + 3 * 71;
    Load unaided;
    unaided.Run(states, false);
    Check(!unaided.NeighborIntact(), "with the mod's states the game's table is overrun");
    Load load;
    load.Run(states, true);
    Check(load.NeighborIntact() && load.AllStatesThere(states) && load.grown == 1, "with room made, all states are there and nothing is overrun");
}

void SeveralMoves() {
    Load load;
    load.Run(100000, true);
    Check(load.grown == 5, "20,000 bytes grow 5 times to hold 100,000 pointers");  // 40k 80k 160k 320k 640k
    Check(load.last_bytes == 20000u * 32 && load.NeighborIntact() && load.AllStatesThere(100000),
          "the last block holds every state and the neighbor is intact");
}

void NotTheLoadersTableIsLeftAlone() {
    {
        FakeMemory memory;
        memory.Write32(kEngine + kEngineTable, 0);
        memory.Write32(kEngine + kEngineCount, 99999);
        Check(EnsureRoom(memory, kEngine) == Room::kEnough && memory.allocations() == 0, "no table, nothing done");
    }
    {
        FakeMemory memory;  // a block that is free in the heap's books
        const uint32_t block = memory.Allocate(64);
        memory.Write32(block - kGameHeaderBytes + kGameHeaderFlagsAt, 0);
        memory.Write32(kEngine + kEngineTable, block);
        memory.Write32(kEngine + kEngineCount, 16);
        Check(EnsureRoom(memory, kEngine) == Room::kEnough && memory.Read32(kEngine + kEngineTable) == block,
              "a block the heap does not hold in use is not touched");
    }
    {
        FakeMemory memory;  // a count the block cannot hold: not a table of this loader
        const uint32_t block = memory.Allocate(64);
        memory.Write32(kEngine + kEngineTable, block);
        memory.Write32(kEngine + kEngineCount, 1000);
        Check(EnsureRoom(memory, kEngine) == Room::kOverfull && memory.Read32(kEngine + kEngineTable) == block &&
                  memory.allocations() == 1,
              "a count larger than the block is reported and the block is left alone");
    }
}

void HeapWithoutRoomChangesNothing() {
    Load load;
    load.Run(5000, true);
    load.memory.Refuse(true);
    uint32_t bytes = 0;
    const uint32_t table = load.memory.Read32(kEngine + kEngineTable);
    Check(EnsureRoom(load.memory, kEngine, &bytes) == Room::kNoMemory, "a refused allocation is reported");
    Check(load.memory.Read32(kEngine + kEngineTable) == table && load.memory.Read32(kEngine + kEngineCount) == 5000 &&
              load.AllStatesThere(5000),
          "and the table is as it was");
}

// The pause menu made states by hand. This is its store as it was: the same two lines the game's
// loader runs, with no look at the table's size. It is here to show the defect and to overrun a
// table on purpose; the checks of the fix drive MakeMenuState and AppendState, which the pause menu
// calls (through MakeMenuStateInEngine), not this copy.
void UnguardedStore(FakeMemory& memory, uint32_t state) {
    const uint32_t count = memory.Read32(kEngine + kEngineCount);
    memory.Write32(memory.Read32(kEngine + kEngineTable) + count * 4, state);
    memory.Write32(kEngine + kEngineCount, count + 1);
}

void MenuStateAtAFullTable() {
    // The table holds exactly 5,000 states, then a menu state is added by hand.
    Load unaided;
    unaided.Run(5000, false);
    UnguardedStore(unaided.memory, 0x5B000000);
    Check(!unaided.NeighborIntact(), "the menu's store as it was writes past a table that is exactly full");
    Check(EnsureRoom(unaided.memory, kEngine) == Room::kOverfull,
          "and it leaves a count of 5,001 in a table of 5,000 that no move can repair");

    Load load;
    load.Run(5000, true);
    Room room = Room::kEnough;
    uint32_t bytes = 0;
    const uint32_t index = AppendState(load.memory, kEngine, 0x5B000000, &room, &bytes);
    Check(index == 5000 && room == Room::kGrown && bytes == 2 * kGameTableBytes, "the menu's state is the 5,001st: the table moves to twice the size");
    Check(load.NeighborIntact(), "nothing is written past the old block");
    const uint32_t moved = load.memory.Read32(kEngine + kEngineTable);
    bool kept = true;
    for (uint32_t n = 0; n < 5000; ++n) kept = kept && load.memory.Read32(moved + n * 4) == 0x5A000000 + n;
    Check(kept && load.memory.Read32(moved + 5000 * 4) == 0x5B000000 && load.memory.Read32(kEngine + kEngineCount) == 5001,
          "the first 5,000 pointers are kept and the menu's state is stored after them");
    Check(load.memory.wild_writes() == 0, "no write left the memory");
}

void MenuStateAtTheSecondLimit() {
    Load load;
    load.Run(10000, true);  // one move at the 5,001st state; the table now holds 10,000
    const uint32_t before = load.memory.Read32(kEngine + kEngineTable);
    Room room = Room::kEnough;
    uint32_t bytes = 0;
    Check(AppendState(load.memory, kEngine, 0x5B000000, &room, &bytes) == 10000 && room == Room::kGrown &&
              bytes == 4 * kGameTableBytes,
          "a menu state at the 10,001st moves the table again");
    Check(load.memory.Read32(kEngine + kEngineTable) != before && load.NeighborIntact(), "to a new block, the heap untouched");
    // The game's own store, after the menu's, goes on in the new table.
    Check(EnsureRoom(load.memory, kEngine) == Room::kEnough, "and the game's own stores have room again");
}

void MenuStateWithRoomChangesNothingElse() {
    Load load;
    load.Run(100, true);
    const uint32_t table = load.memory.Read32(kEngine + kEngineTable);
    Room room = Room::kGrown;
    Check(AppendState(load.memory, kEngine, 0x5B000000, &room) == 100 && room == Room::kEnough &&
              load.memory.Read32(kEngine + kEngineTable) == table && load.memory.allocations() == 2,
          "with room in the table the state is stored in place, no block is asked for");
}

void MenuStateNotStored() {
    {
        FakeMemory memory;  // no table: nothing to store in
        memory.Write32(kEngine + kEngineTable, 0);
        Check(AppendState(memory, kEngine, 0x5B000000) == kNoState && memory.Read32(kEngine + kEngineCount) == 0,
              "no table: not stored, count unchanged");
    }
    {
        Load load;
        load.Run(5000, true);
        load.memory.Refuse(true);
        Room room = Room::kEnough;
        Check(AppendState(load.memory, kEngine, 0x5B000000, &room) == kNoState && room == Room::kNoMemory &&
                  load.memory.Read32(kEngine + kEngineCount) == 5000 && load.NeighborIntact(),
              "the heap has no block: not stored, count unchanged, nothing overrun");
    }
    {
        Load load;
        load.Run(5000, false);
        UnguardedStore(load.memory, 1);  // already written past the table
        Room room = Room::kEnough;
        const uint32_t count = load.memory.Read32(kEngine + kEngineCount);
        Check(AppendState(load.memory, kEngine, 0x5B000000, &room) == kNoState && room == Room::kOverfull &&
                  load.memory.Read32(kEngine + kEngineCount) == count,
              "a table already overrun is reported and nothing more is written");
    }
}

// The hook on the game's own store (sub_8268D578) asks RoomForGameStore whether the store may go on.
void GameStoreMayGoOnWithRoom() {
    {
        Load load;
        load.Run(10, true);
        Room room = Room::kGrown;
        Check(RoomForGameStore(load.memory, kEngine, &room) && room == Room::kEnough, "room in the table: the game's store goes on");
    }
    {
        Load load;
        load.Run(5000, true);  // exactly full
        Room room = Room::kEnough;
        uint32_t bytes = 0;
        Check(RoomForGameStore(load.memory, kEngine, &room, &bytes) && room == Room::kGrown && bytes == 2 * kGameTableBytes &&
                  load.NeighborIntact(),
              "a full table is moved and the game's store goes on in the new block");
    }
}

void GameStoreRefusedWhenTheTableCannotTakeIt() {
    {
        Load load;
        load.Run(5000, true);
        load.memory.Refuse(true);
        Room room = Room::kEnough;
        Check(!RoomForGameStore(load.memory, kEngine, &room) && room == Room::kNoMemory &&
                  load.memory.Read32(kEngine + kEngineCount) == 5000 && load.NeighborIntact(),
              "no block to move the table to: the game's store is refused, nothing written");
    }
    {
        Load load;
        load.Run(5000, false);
        UnguardedStore(load.memory, 1);  // the table holds 5,000 and counts 5,001: written past before this
        const uint32_t allocations = load.memory.allocations();
        Room room = Room::kEnough;
        Check(!RoomForGameStore(load.memory, kEngine, &room) && room == Room::kOverfull,
              "a table that is already overrun: the game's store is refused");
        Check(load.memory.Read32(kEngine + kEngineCount) == 5001 && load.memory.allocations() == allocations,
              "and nothing is moved, counted or allocated");
    }
    Check(Refuses(Room::kNoMemory) && Refuses(Room::kOverfull) && !Refuses(Room::kEnough) && !Refuses(Room::kGrown),
          "only the two rooms that leave no place for a pointer refuse");
}

// A menu state the table cannot take: the object comes back to the heap, once, every time.
void RefusedMenuStateGoesBackToTheHeap() {
    {
        Load load;  // exactly full, and the heap has room for small blocks only
        load.Run(5000, true);
        load.memory.RefuseAbove(1000);
        uint32_t index = 77;
        Room room = Room::kEnough;
        Check(MakeMenuState(load.memory, kEngine, &index, &room) == 0 && room == Room::kNoMemory && index == 77,
              "no block for a larger table: no state, no index");
        Check(load.memory.made() == 1 && load.memory.constructed() == 1 && load.memory.LiveObjects() == 0 &&
                  load.memory.bad_frees() == 0,
              "the object that was made is given back, once");
        Check(load.memory.Read32(kEngine + kEngineCount) == 5000 && load.NeighborIntact() && load.AllStatesThere(5000),
              "and the table is as it was");
        for (int n = 0; n < 999; ++n) MakeMenuState(load.memory, kEngine, &index);
        Check(load.memory.made() == 1000 && load.memory.LiveObjects() == 0 && load.memory.bad_frees() == 0,
              "a thousand retries leave no object behind");
    }
    {
        Load load;  // a table already overrun
        load.Run(5000, false);
        UnguardedStore(load.memory, 1);
        for (int n = 0; n < 10; ++n) MakeMenuState(load.memory, kEngine, nullptr);
        Check(load.memory.made() == 10 && load.memory.LiveObjects() == 0 && load.memory.bad_frees() == 0 &&
                  load.memory.Read32(kEngine + kEngineCount) == 5001,
              "an overrun table: ten tries, ten objects given back, the count not touched");
    }
    {
        FakeGuest memory;  // no table at all
        memory.Write32(kEngine + kEngineTable, 0);
        Check(MakeMenuState(memory, kEngine, nullptr) == 0 && memory.made() == 1 && memory.LiveObjects() == 0 &&
                  memory.Read32(kEngine + kEngineCount) == 0,
              "no table: no state, the object given back");
    }
}

// The pause menu's call path: what CreateUIMenuState runs to make a state, driven end to end on the
// made-up guest. Every check here fails when the table's store in that path goes back to the two
// unguarded lines.
bool Tail(const FakeGuest& guest, std::initializer_list<uint32_t> calls) {
    const auto& log = guest.log();
    if (log.size() < calls.size()) return false;
    size_t at = log.size() - calls.size();
    for (uint32_t call : calls)
        if (log[at++] != call) return false;
    return true;
}

void MenuCallPathAtAFullTable() {
    Load load;
    load.Run(5000, true);  // exactly full
    uint32_t index = 0;
    Room room = Room::kEnough;
    uint32_t bytes = 0;
    const uint32_t state = MakeMenuState(load.memory, kEngine, &index, &room, &bytes);
    Check(state != 0 && index == 5000 && room == Room::kGrown && bytes == 2 * kGameTableBytes,
          "the menu's state is the 5,001st and the table moves to twice the size");
    Check(load.NeighborIntact() && load.memory.wild_writes() == 0, "nothing is written past the old block");
    const uint32_t moved = load.memory.Read32(kEngine + kEngineTable);
    bool kept = true;
    for (uint32_t n = 0; n < 5000; ++n) kept = kept && load.memory.Read32(moved + n * 4) == 0x5A000000 + n;
    Check(kept && load.memory.Read32(moved + 5000 * 4) == state && load.memory.Read32(kEngine + kEngineCount) == 5001,
          "the 5,000 pointers are carried over and the menu's state is stored after them");
    Check(load.memory.Read32(state) == FakeGuest::kMenuVtable && load.memory.constructed() == 1 &&
              load.memory.LiveObjects() == 1 && load.memory.bad_frees() == 0,
          "the object is the constructed UIMenu and stays in the heap");
    Check(Tail(load.memory, {kMenuStateBytes, 0xC0DE0000u, 2 * kGameTableBytes}),
          "the game is asked for the object, then its construction, then the larger table, and nothing is freed");
}

void MenuCallPathAtTheSecondLimit() {
    Load load;
    load.Run(10000, true);
    uint32_t index = 0;
    Room room = Room::kEnough;
    uint32_t bytes = 0;
    Check(MakeMenuState(load.memory, kEngine, &index, &room, &bytes) != 0 && index == 10000 && room == Room::kGrown &&
              bytes == 4 * kGameTableBytes && load.NeighborIntact(),
          "the 10,001st state moves the table to 80,000 bytes and the heap is untouched");
}

void MenuCallPathWithRoom() {
    Load load;
    load.Run(100, true);
    const uint32_t table = load.memory.Read32(kEngine + kEngineTable);
    uint32_t index = 0;
    Room room = Room::kGrown;
    const uint32_t state = MakeMenuState(load.memory, kEngine, &index, &room);
    Check(state != 0 && index == 100 && room == Room::kEnough && load.memory.Read32(kEngine + kEngineTable) == table &&
              load.memory.Read32(table + 100 * 4) == state && Tail(load.memory, {kMenuStateBytes, 0xC0DE0000u}),
          "with room in the table the state is stored in place and no block is asked for");
}

void MenuStatesAcrossTheLimit() {
    Load load;
    load.Run(4990, true);  // the loader is 10 states short of the limit when the menu starts
    const uint32_t first_table = load.memory.Read32(kEngine + kEngineTable);
    bool in_place = true;
    for (uint32_t n = 0; n < 30; ++n) {
        uint32_t index = 0;
        const uint32_t state = MakeMenuState(load.memory, kEngine, &index);
        const uint32_t table = load.memory.Read32(kEngine + kEngineTable);
        in_place = in_place && state != 0 && index == 4990 + n && load.memory.Read32(table + index * 4) == state;
    }
    Check(in_place, "thirty menu states over the limit each get the next place in the table");
    Check(load.memory.Read32(kEngine + kEngineTable) != first_table && load.memory.Read32(kEngine + kEngineCount) == 5020 &&
              load.NeighborIntact() && load.memory.LiveObjects() == 30 && load.memory.bad_frees() == 0,
          "the table moved once, nothing was overrun, and no object was given back");
}

void Sizes() {
    Check(GrownBytes(20000, 20004) == 40000, "double");
    Check(GrownBytes(20000, 90000) == 160000, "doubled until it holds the pointers");
    Check(GrownBytes(0, 4) == 4, "from nothing");
}

}  // namespace

int main() {
    TableGrowsOnlyWhenFull();
    TheGameAloneOverrunsItsTable();
    TableGrowsPastTheGamesLimit();
    ModSizedStatechart();
    SeveralMoves();
    NotTheLoadersTableIsLeftAlone();
    HeapWithoutRoomChangesNothing();
    MenuStateAtAFullTable();
    MenuStateAtTheSecondLimit();
    MenuStateWithRoomChangesNothingElse();
    MenuStateNotStored();
    GameStoreMayGoOnWithRoom();
    GameStoreRefusedWhenTheTableCannotTakeIt();
    RefusedMenuStateGoesBackToTheHeap();
    MenuCallPathAtAFullTable();
    MenuCallPathAtTheSecondLimit();
    MenuCallPathWithRoom();
    MenuStatesAcrossTheLimit();
    Sizes();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
