#pragma once
// Watching guest memory for CPU writes (host side; no PS4 counterpart).
//
// The GPU library keeps video-memory copies of buffers that shaders only read; a copy stays
// valid while nothing wrote the memory behind it. GPU writes the GPU library tracks itself;
// CPU writes are caught here: a watched range is made read-only, and the first write to each
// 64 KiB unit of it faults, is recorded (the unit's generation moves on) and goes through after
// the unit is made writable again. Writes the host operating system makes (file reads into
// guest buffers) cannot fault in user mode: libkernel notes them before making them
// (note_write). Unmapping or re-protecting guest memory forgets the units there.
//
// Only memory libkernel mapped for the guest, read-write and seen through one virtual address
// (no aliased direct memory) can be watched; anything else is refused, and callers then read
// the memory in place. Units written again and again (a ring of per-frame constants) become
// "hot" and are not watched again: copies of them would be stale at every use.
//
// Windows only for now (vectored exception handler); elsewhere nothing can be watched.

#include <cstdint>

#include "ps4/common.hpp"

namespace ps4::libkernel::guest_watch {

/// The size and alignment of the units writes are recorded in.
inline constexpr uint64_t kUnit = 64 * 1024;

/// Starts watching CPU writes to [begin, end) (makes its units read-only where they are not
/// yet). On success `*generation` is the generation to pass to written_since later: writes
/// made after this call are reported. False if the range cannot be watched.
PS4_API bool watch(uint64_t begin, uint64_t end, uint64_t* generation);

/// Whether [begin, end) may have been written since `generation` (from watch): a write was
/// recorded there after it, or part of the range is not watched (any more).
PS4_API bool written_since(uint64_t begin, uint64_t end, uint64_t generation);

/// A write that will not fault: the units of [begin, end) count as written and are made
/// writable (call before the write; the host OS writing into guest memory).
PS4_API void note_write(uint64_t begin, uint64_t end);

/// A write the host OS makes over some time (a file read into guest memory): begin_write before
/// it - a note_write, and from then on the range's units cannot be watched or owned - and
/// end_write with the same range after it. (A kernel-mode write to a page protected meanwhile
/// would fail the call, with part of the data not read.)
PS4_API void begin_write(uint64_t begin, uint64_t end);
PS4_API void end_write(uint64_t begin, uint64_t end);

/// What a fetch gave for a unit:
///  * Nothing: the owner holds nothing newer; guest memory is left as it is, and the unit goes
///    back to the CPU.
///  * Bytes: its kUnit current bytes (in `out`); they go to guest memory, the unit to the CPU.
///  * BytesSoFar: its bytes so far, while writes of the owner's to it are still on their way
///    (and will reach guest memory later). They go to guest memory and the unit becomes
///    readable, but stays owned: the first CPU write to it fetches it again, which then waits
///    for those writes - a write made before they land would be overwritten by them.
enum class Fetched { Nothing, Bytes, BytesSoFar };

/// GPU-owned memory: the GPU library keeps the current bytes of some units in video memory.
/// `fetch` writes a unit's current bytes to `out` (waiting for the GPU as needed). Called on
/// the thread whose access faulted, without the watch's lock.
using Fetch = Fetched (*)(uint64_t begin, uint64_t end, void* out);
PS4_API void set_owner(Fetch fetch);

/// Hands [begin, end)'s units to the owner: they are made inaccessible, and the first CPU
/// access to one (read or write; a note_write too) fetches its bytes from the owner into guest
/// memory, after which it is ordinary writable memory again (or readable, still owned: see
/// Fetched::BytesSoFar; owning such a unit again makes it inaccessible again). `*generation` is for
/// owned_since. False if the range cannot be owned (as for watch, or no owner is set).
PS4_API bool own(uint64_t begin, uint64_t end, uint64_t* generation);

/// Whether all of [begin, end) is still owned and nothing touched it since `generation`.
PS4_API bool owned_since(uint64_t begin, uint64_t end, uint64_t generation);

/// The current generation, without taking the watch's lock: when it equals a range's
/// generation from watch (or a later check), nothing at all was recorded since, so the range is
/// unchanged if it was clean then (a cheap first check before written_since).
PS4_API uint64_t generation();

/// Forgets [begin, end): unmapped or re-protected by the guest (libkernel's memory calls).
/// Its units count as written and are no longer watched; protections are left as they are.
PS4_API void forget(uint64_t begin, uint64_t end);

struct Stats {
    uint64_t faults = 0;   // writes caught
    uint64_t noted = 0;    // note_write calls that touched watched units
    uint64_t watched = 0;  // units watched now
    uint64_t hot = 0;      // units given up on
    uint64_t refused = 0;  // watch and own calls refused: of them
    uint64_t refused_view = 0;  // not guest memory seen only at that address, or not CPU-writable
    uint64_t refused_hot = 0;   // a hot unit (or one being fetched) in the range
    uint64_t refused_writing = 0;  // the OS is writing there (begin_write)
    uint64_t owned = 0;    // units owned now
    uint64_t fetched = 0;  // owned units given back on a CPU access
    uint64_t read_only = 0;  // fetches that left the unit owned, readable (Fetched::BytesSoFar)
};
PS4_API Stats stats();

}  // namespace ps4::libkernel::guest_watch
