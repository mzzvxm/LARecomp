// The race snapshot's records past the eighth car (race_snapshot.h).

#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>

#include <atomic>
#include <cstring>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "race_snapshot.h"

namespace {

using namespace mc::race_snapshot;

// The block for the extra records, made the first time a ninth car needs it.
uint32_t Extra() {
    static std::atomic<uint32_t> block{0};
    uint32_t found = block.load();
    if (found) return found;
    auto* memory = larecomp::guest::AddressSpace();
    auto* runtime = REX_RUNTIME();
    found = memory && runtime ? memory->SystemHeapAlloc(kExtraSize, 0x10) : 0;
    if (!found) {
        LARECOMP_APP_ERROR("[race-snapshot] no guest memory for the cars past the eighth");
        return 0;
    }
    std::memset(runtime->GetMembase().GetBase() + found, 0, kExtraSize);
    block.store(found);
    return found;
}

void Redirect(PPCRegister& record, uint32_t object, uint32_t list) {
    if (record.u32 < object + list + kGameRecords * kRecordSize) return;
    record.u64 = Record(object, list, record.u32, Extra());
}

}  // namespace

// 0x822616CC and 0x822619E4, before a car's record is filled. r3 = the record,
// r23 = the snapshot.
void Hook_RaceSnapshotStart(PPCRegister& r3, PPCRegister& r23) { Redirect(r3, r23.u32, kStartList); }
void Hook_RaceSnapshotFinish(PPCRegister& r3, PPCRegister& r23) { Redirect(r3, r23.u32, kFinishList); }

// 0x82261838 and 0x82261B50, before a car is put back from its record. r24 = the
// snapshot.
void Hook_RaceSnapshotRestoreStart(PPCRegister& r3, PPCRegister& r24) { Redirect(r3, r24.u32, kStartList); }
void Hook_RaceSnapshotRestoreFinish(PPCRegister& r3, PPCRegister& r24) { Redirect(r3, r24.u32, kFinishList); }
