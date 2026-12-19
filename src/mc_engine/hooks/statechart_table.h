#pragma once
// The table of states the game's statechart loader fills.
//
// The loader (sub_82693E10) makes room for the states of the statecharts it loads in
// one block of 20,000 bytes, a pointer for each of 5,000 states, and stores a pointer in
// it every time a state is made (sub_8268D578: table[count++] = state), with no look at
// the block's size. The same table serves every statechart the game loads at start. A
// state is a `<state>` element, and each copy an `<include>` makes counts: the owned-car
// lists at 255 rows, the showroom at its roster, the states a mod's statechart adds. The
// game's own files with those rows come to about 4,700, so a mod that adds a few hundred
// states goes past 5,000, the loader writes over the block that follows the table, and
// the game stops later with a failed free or a call to address 0xCDCDCDCD.
//
// EnsureRoom is called before each state is made. It moves the table to a block of
// twice the size when the next pointer would not fit, and leaves everything else
// alone. It is written against a small memory interface so a test can run it on a
// made-up memory (statechart_table_test.cpp); the game's side is statechart_table.cpp.
//
// Two places store into the table: the game's own sub_8268D578 (a hook makes room before
// it, RoomForGameStore) and the pause menu's states, which it makes by hand (MakeMenuState,
// which makes room and then stores like the game does). Nothing else writes the table or the
// count: the engine's constructor and destructor only reset the count, the loader only
// makes the table. discord_hooks.cpp (FindUiElement) reads the table, one fresh load per
// call; the block it was moved from is never freed, so a read during a move stays valid.
//
// When the table cannot take another pointer (no block from the game's heap, or it holds
// fewer pointers than its count) no state is stored. The hook then ends sub_8268D578 with
// a null state. Its one caller, sub_82691D00, tests for that: it frees the two name
// strings it holds and returns null. That function has two callers. The loader itself
// (sub_82693E10) tests the result, skips the state's elements and clears its own "all
// went well" flag. The other (sub_82692378, a state looked up by name) reads the state's
// +32 without a test, so a refused store there ends in a read of guest address 32, which
// faults (the first 64 KiB are protected): a stop at once where the game's own store
// would have written on past the table.
//
//   struct Memory {
//       uint32_t Read32(uint32_t at);                // big-endian guest word
//       void Write32(uint32_t at, uint32_t value);
//       uint32_t Allocate(uint32_t bytes);           // from the game's own heap; 0 = none
//       void Copy(uint32_t to, uint32_t from, uint32_t bytes);
//   };

#include <cstdint>

namespace mc::statechart {

constexpr uint32_t kEngineTable = 76;   // engine+76: the table of state pointers
constexpr uint32_t kEngineCount = 80;   // engine+80: how many states it holds
constexpr uint32_t kPointerBytes = 4;
// The game's heap puts 16 bytes before each block; the block's size is the word at +4.
constexpr uint32_t kHeapHeaderBytes = 16;
constexpr uint32_t kHeapHeaderSize = 4;
constexpr uint32_t kHeapHeaderFlags = 12;
constexpr uint32_t kHeapInUse = 0x10;
// The size the game gives the loader's table (and so the most states a statechart
// could have without help): 20,000 bytes.
constexpr uint32_t kGameTableBytes = 20000;
// No table is grown past this; a count that needs more is not a statechart.
constexpr uint32_t kLargestTableBytes = 64u << 20;

enum class Room {
    kEnough,    // the next pointer fits, or this is not a table this code knows
    kGrown,     // moved to a larger block
    kNoMemory,  // the game's heap had no block of the size: nothing was changed
    kOverfull,  // the table holds fewer pointers than the count says: it was overrun before; nothing was changed
};

// The size of the block a table of `have` bytes moves to so `needed` bytes fit.
constexpr uint32_t GrownBytes(uint32_t have, uint32_t needed) {
    uint32_t bytes = have < kPointerBytes ? kPointerBytes : have;
    while (bytes < needed) bytes *= 2;
    return bytes;
}

template <class Memory>
Room EnsureRoom(Memory& memory, uint32_t engine, uint32_t* grown_bytes = nullptr) {
    const uint32_t table = memory.Read32(engine + kEngineTable);
    if (!table) return Room::kEnough;
    const uint32_t count = memory.Read32(engine + kEngineCount);
    const uint32_t header = table - kHeapHeaderBytes;
    const uint32_t have = memory.Read32(header + kHeapHeaderSize);
    // A block of the game's heap in use; anything else is not the loader's table and is
    // left to the game.
    if ((memory.Read32(header + kHeapHeaderFlags) & kHeapInUse) == 0 || have % kPointerBytes != 0 ||
        have > kLargestTableBytes)
        return Room::kEnough;
    // The block is smaller than what the count says it holds: something wrote past it
    // already, and no move can undo that.
    if (count > have / kPointerBytes) return Room::kOverfull;
    const uint32_t needed = (count + 1) * kPointerBytes;
    if (needed <= have) return Room::kEnough;

    const uint32_t bytes = GrownBytes(have, needed);
    if (bytes > kLargestTableBytes) return Room::kNoMemory;
    const uint32_t fresh = memory.Allocate(bytes);
    if (!fresh) return Room::kNoMemory;
    memory.Copy(fresh, table, count * kPointerBytes);
    memory.Write32(engine + kEngineTable, fresh);
    if (grown_bytes) *grown_bytes = bytes;
    return Room::kGrown;
}

// True when no state can be stored in the table after EnsureRoom said `room`.
constexpr bool Refuses(Room room) { return room == Room::kNoMemory || room == Room::kOverfull; }

// What the hook on the game's sub_8268D578 does before the game's own store: make room.
// Returns whether the game's store may go on; when it may not (Refuses) the hook makes no
// state. `room` and `grown_bytes` report what EnsureRoom did.
template <class Memory>
bool RoomForGameStore(Memory& memory, uint32_t engine, Room* room = nullptr, uint32_t* grown_bytes = nullptr) {
    const Room made = EnsureRoom(memory, engine, grown_bytes);
    if (room) *room = made;
    return !Refuses(made);
}

constexpr uint32_t kNoState = 0xFFFFFFFFu;

// The store the game makes after it has made a state (table[count++] = state), with room
// made first. Returns the index the state has, or kNoState when it was not stored: no
// table, a table already overrun, or no block from the game's heap. `room` and
// `grown_bytes` report what EnsureRoom did.
template <class Memory>
uint32_t AppendState(Memory& memory, uint32_t engine, uint32_t state, Room* room = nullptr,
                     uint32_t* grown_bytes = nullptr) {
    if (!RoomForGameStore(memory, engine, room, grown_bytes)) return kNoState;
    const uint32_t table = memory.Read32(engine + kEngineTable);
    if (!table) return kNoState;
    const uint32_t count = memory.Read32(engine + kEngineCount);
    memory.Write32(table + count * kPointerBytes, state);
    memory.Write32(engine + kEngineCount, count + 1);
    return count;
}

// The size of the object the class factory makes for a "UIMenu" state (sub_82222080).
constexpr uint32_t kMenuStateBytes = 56;

// The pause menu's way to make a UIMenu state by hand: the object from the game's heap, its
// constructor, and its place in the table (AppendState). When the table cannot take it the
// object goes back to the heap and the result is 0, so a menu that is asked again does not
// leave one object behind each time. `index` gets the state's place in the table. A Guest is
// a Memory with two more calls:
//   void Free(uint32_t block);                // to the game's heap
//   void ConstructMenuState(uint32_t state);  // the UI object's constructor and the UIMenu vtable
template <class Guest>
uint32_t MakeMenuState(Guest& guest, uint32_t engine, uint32_t* index, Room* room = nullptr,
                       uint32_t* grown_bytes = nullptr) {
    const uint32_t state = guest.Allocate(kMenuStateBytes);
    if (!state) return 0;
    guest.ConstructMenuState(state);
    const uint32_t at = AppendState(guest, engine, state, room, grown_bytes);
    if (at == kNoState) {
        guest.Free(state);
        return 0;
    }
    if (index) *index = at;
    return state;
}

// The game's side (statechart_table.cpp), on the guest memory and with the log lines.
// `construct_fn` is the UI object's constructor and `vtable` the UIMenu class's.
uint32_t MakeMenuStateInEngine(uint32_t engine, uint32_t construct_fn, uint32_t vtable, uint32_t* index);

}  // namespace mc::statechart
