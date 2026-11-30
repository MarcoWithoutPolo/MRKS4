// libkernel: direct and flexible memory, and the guest address-space table behind
// munmap / mprotect / query.
//
// Model (our own design; PS4 facts: the 6 GiB direct-memory pool, protection bits, errnos):
//  * Direct memory is the PS4's physical pool that CPU and GPU share. Here it is one host
//    shared-memory section of kDirectMemorySize bytes, reserved but not committed.
//    sceKernelAllocateDirectMemory hands out offsets in it (first fit); mapping maps a view of
//    the section into guest address space and commits it. Mapping one physical range twice
//    aliases the same bytes, as on the PS4. Released memory keeps its host pages (they are
//    reused by the next allocation of that range).
//  * Flexible memory is private, anonymous memory (malloc arenas and the like).
//  * A reserved range (sceKernelReserveVirtualRange) holds address space with nothing behind
//    it, on the host as well (one reserved, inaccessible host region), so neither our
//    allocator nor the host's lands there. Fixed mappings inside it:
//      - flexible memory is committed in place, at PS4 page granularity (16 KiB, which titles
//        use for guard pages); unmapping it decommits it;
//      - direct memory (a view of the shared section) cannot go into a reserved host region,
//        so the region is released and the parts on either side are reserved again; that needs
//        64 KiB alignment and a region with nothing committed in it yet.
//    sceKernelMunmap may cover several adjacent pieces at once. A host region is released when
//    no piece of it is left (until then unmapped pieces stay reserved on the host, unused).
//  * Guest code runs natively, so a guest address is a host address. Mappings go into
//    [kArenaBase, kArenaEnd) (below 1 TiB, so GPU addresses fit in 40 bits) unless the title
//    asks for a fixed address.
//  * Host protection follows the CPU bits; GPU-visible memory stays host read/write even when
//    the CPU bits say otherwise, because our GPU emulation reads and writes it natively.
//
// Loud limits (std::runtime_error, never a silent success): host views are 64 KiB granular
// (Windows), so physical offsets and addresses of direct mappings must be 64 KiB aligned;
// unmapping or releasing part of a mapping and executable direct memory are not supported.
// Title bugs whose PS4 error code is not documented in our references (mapping or releasing
// unallocated memory, querying an unmapped address) also fail loudly instead of guessing.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/guest_watch.h"
#include "image_map.hpp"
#include "ps4/libkernel.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <cerrno>
#  include <sys/mman.h>
#  include <unistd.h>
#endif

namespace ps4::libkernel {
namespace {

constexpr uint64_t kPage = 0x4000;              // PS4 page
constexpr uint64_t kHostGranule = 0x10000;      // host view / allocation granularity
constexpr uint64_t kArenaBase = 0x200000000;    // 8 GiB
constexpr uint64_t kArenaEnd = 0x10000000000;   // 1 TiB

bool is_pow2(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

int32_t sce(int32_t err) { return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(err)); }

std::string hex(uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

// ---- Host platform layer -------------------------------------------------------------
#if defined(_WIN32)
DWORD host_protect(int32_t prot, bool executable_ok) {
    const bool cpu_r = prot & kProtCpuRead, cpu_w = prot & kProtCpuWrite, cpu_x = prot & kProtCpuExec;
    const bool gpu = prot & (kProtGpuRead | kProtGpuWrite);
    if (cpu_x && !executable_ok) throw std::runtime_error("executable direct memory is not supported yet");
    if (cpu_x) return cpu_w ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    if (cpu_w || gpu) return PAGE_READWRITE;
    if (cpu_r) return PAGE_READONLY;
    return PAGE_NOACCESS;
}

/// True if [addr, addr+len) is entirely free host address space.
bool host_range_free(uint64_t addr, uint64_t len, uint64_t* next) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof mbi) == 0) {
        *next = addr + kHostGranule;
        return false;
    }
    const uint64_t region_end = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
    if (mbi.State == MEM_FREE && region_end >= addr + len) return true;
    *next = region_end;
    return false;
}

class PhysicalPool {
public:
    PhysicalPool() {
        section_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE,
                                      static_cast<DWORD>(kDirectMemorySize >> 32),
                                      static_cast<DWORD>(kDirectMemorySize & 0xFFFFFFFFu), nullptr);
        if (section_ == nullptr) {
            throw std::runtime_error("cannot create the direct-memory section (error " +
                                     std::to_string(GetLastError()) + ")");
        }
    }
    /// Maps physical [offset, offset+len) at `at`; nullptr if the address is taken.
    void* map(uint64_t offset, uint64_t len, uint64_t at) {
        void* p = MapViewOfFileEx(section_, FILE_MAP_READ | FILE_MAP_WRITE, static_cast<DWORD>(offset >> 32),
                                  static_cast<DWORD>(offset & 0xFFFFFFFFu), static_cast<SIZE_T>(len),
                                  reinterpret_cast<void*>(at));
        if (p == nullptr) return nullptr;
        if (VirtualAlloc(p, static_cast<SIZE_T>(len), MEM_COMMIT, PAGE_READWRITE) == nullptr) {
            const DWORD e = GetLastError();
            UnmapViewOfFile(p);
            throw std::runtime_error("cannot commit direct memory (error " + std::to_string(e) + ")");
        }
        return p;
    }
    static void unmap(uint64_t at, uint64_t) { UnmapViewOfFile(reinterpret_cast<void*>(at)); }
    /// Maps physical [offset, offset+len) over the placeholder that is exactly [at, at+len):
    /// placeholder views take page-aligned offsets and addresses (no 64 KiB rule). nullptr if
    /// the host refuses.
    void* map_into_placeholder(uint64_t offset, uint64_t len, uint64_t at);
    /// Unmaps such a view and leaves the placeholder in its place.
    static void unmap_to_placeholder(uint64_t at);

private:
    HANDLE section_ = nullptr;
};

// Placeholders (Windows 10 1803 and later; documented Win32 values, defined here when the
// headers predate them). Looked up at run time so an older host only loses this path.
#  ifndef MEM_RESERVE_PLACEHOLDER
#    define MEM_RESERVE_PLACEHOLDER 0x00040000
#  endif
#  ifndef MEM_REPLACE_PLACEHOLDER
#    define MEM_REPLACE_PLACEHOLDER 0x00004000
#  endif
#  ifndef MEM_PRESERVE_PLACEHOLDER
#    define MEM_PRESERVE_PLACEHOLDER 0x00000002
#  endif
#  ifndef MEM_COALESCE_PLACEHOLDERS
#    define MEM_COALESCE_PLACEHOLDERS 0x00000001
#  endif
struct PlaceholderApi {
    using VirtualAlloc2Fn = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, void*, ULONG);
    using MapViewOfFile3Fn = PVOID(WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, void*, ULONG);
    using UnmapViewOfFile2Fn = BOOL(WINAPI*)(HANDLE, PVOID, ULONG);
    VirtualAlloc2Fn virtual_alloc2 = nullptr;
    MapViewOfFile3Fn map_view3 = nullptr;
    UnmapViewOfFile2Fn unmap_view2 = nullptr;
};
const PlaceholderApi* placeholder_api() {
    static const PlaceholderApi api = [] {
        PlaceholderApi a;
        if (HMODULE kb = GetModuleHandleW(L"kernelbase.dll"); kb != nullptr) {
            a.virtual_alloc2 = reinterpret_cast<PlaceholderApi::VirtualAlloc2Fn>(GetProcAddress(kb, "VirtualAlloc2"));
            a.map_view3 = reinterpret_cast<PlaceholderApi::MapViewOfFile3Fn>(GetProcAddress(kb, "MapViewOfFile3"));
            a.unmap_view2 = reinterpret_cast<PlaceholderApi::UnmapViewOfFile2Fn>(GetProcAddress(kb, "UnmapViewOfFile2"));
        }
        return a;
    }();
    return api.virtual_alloc2 != nullptr && api.map_view3 != nullptr && api.unmap_view2 != nullptr ? &api : nullptr;
}

void* PhysicalPool::map_into_placeholder(uint64_t offset, uint64_t len, uint64_t at) {
    void* p = placeholder_api()->map_view3(section_, GetCurrentProcess(), reinterpret_cast<void*>(at), offset,
                                           static_cast<SIZE_T>(len), MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE,
                                           nullptr, 0);
    if (p == nullptr) return nullptr;
    if (VirtualAlloc(p, static_cast<SIZE_T>(len), MEM_COMMIT, PAGE_READWRITE) == nullptr) {
        const DWORD e = GetLastError();
        placeholder_api()->unmap_view2(GetCurrentProcess(), p, MEM_PRESERVE_PLACEHOLDER);
        throw std::runtime_error("cannot commit direct memory (error " + std::to_string(e) + ")");
    }
    return p;
}
void PhysicalPool::unmap_to_placeholder(uint64_t at) {
    placeholder_api()->unmap_view2(GetCurrentProcess(), reinterpret_cast<void*>(at), MEM_PRESERVE_PLACEHOLDER);
}

/// Reserves [at, at+len) (64 KiB aligned) as one placeholder; false if any of it is taken.
bool host_reserve_placeholder(uint64_t at, uint64_t len) {
    const PlaceholderApi* api = placeholder_api();
    return api != nullptr && api->virtual_alloc2(GetCurrentProcess(), reinterpret_cast<void*>(at), static_cast<SIZE_T>(len),
                                                 MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0) != nullptr;
}
/// Makes `boundary` a placeholder boundary (splits the placeholder that spans it).
void split_placeholder_at(uint64_t boundary) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(boundary), &mbi, sizeof mbi) == 0) {
        throw std::runtime_error("placeholder at " + hex(boundary) + " cannot be queried");
    }
    const uint64_t base = reinterpret_cast<uint64_t>(mbi.AllocationBase);
    if (base == boundary) return;  // already a boundary
    if (mbi.State != MEM_RESERVE ||
        !VirtualFree(reinterpret_cast<void*>(base), static_cast<SIZE_T>(boundary - base),
                     MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
        throw std::runtime_error("cannot split the placeholder at " + hex(base) + " at " + hex(boundary) +
                                 " (error " + std::to_string(GetLastError()) + ")");
    }
}
/// Releases a placeholder region (no views left in it).
void host_release_placeholders(uint64_t at, uint64_t len) {
    guest_watch::forget(at, at + len);
    VirtualFree(reinterpret_cast<void*>(at), static_cast<SIZE_T>(len), MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
    VirtualFree(reinterpret_cast<void*>(at), 0, MEM_RELEASE);
}

void* host_map_private(uint64_t len, uint64_t at) {
    return VirtualAlloc(reinterpret_cast<void*>(at), static_cast<SIZE_T>(len), MEM_RESERVE | MEM_COMMIT,
                        PAGE_READWRITE);
}
void host_unmap_private(uint64_t at, uint64_t) { VirtualFree(reinterpret_cast<void*>(at), 0, MEM_RELEASE); }

/// Holds [at, at+len) as inaccessible address space; false if any of it is taken.
bool host_reserve(uint64_t len, uint64_t at) {
    return VirtualAlloc(reinterpret_cast<void*>(at), static_cast<SIZE_T>(len), MEM_RESERVE, PAGE_NOACCESS) != nullptr;
}
void host_release(uint64_t at, uint64_t len) {
    guest_watch::forget(at, at + len);
    VirtualFree(reinterpret_cast<void*>(at), 0, MEM_RELEASE);
}
/// Backs [at, at+len) of a reserved region with read/write memory (page granular).
bool host_commit(uint64_t at, uint64_t len) {
    return VirtualAlloc(reinterpret_cast<void*>(at), static_cast<SIZE_T>(len), MEM_COMMIT, PAGE_READWRITE) != nullptr;
}
/// Returns committed pages of a reserved region to the reserved state.
void host_decommit(uint64_t at, uint64_t len) {
    guest_watch::forget(at, at + len);
    VirtualFree(reinterpret_cast<void*>(at), static_cast<SIZE_T>(len), MEM_DECOMMIT);
}

void host_set_protect(uint64_t at, uint64_t len, int32_t prot, bool executable_ok) {
    guest_watch::forget(at, at + len);  // (the protection a watch set is replaced)
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), static_cast<SIZE_T>(len), host_protect(prot, executable_ok), &old)) {
        throw std::runtime_error("VirtualProtect failed at " + hex(at) + " (error " + std::to_string(GetLastError()) + ")");
    }
}
#else
int host_protect(int32_t prot, bool executable_ok) {
    const bool gpu = prot & (kProtGpuRead | kProtGpuWrite);
    if ((prot & kProtCpuExec) && !executable_ok) throw std::runtime_error("executable direct memory is not supported yet");
    int p = PROT_NONE;
    if ((prot & kProtCpuRead) || gpu) p |= PROT_READ;
    if ((prot & kProtCpuWrite) || gpu) p |= PROT_WRITE;
    if (prot & kProtCpuExec) p |= PROT_EXEC;
    return p;
}

bool host_range_free(uint64_t addr, uint64_t len, uint64_t* next) {
    void* p = mmap(reinterpret_cast<void*>(addr), len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) {
        *next = addr + kHostGranule;
        return false;
    }
    munmap(p, len);
    return true;
}

class PhysicalPool {
public:
    PhysicalPool() {
        fd_ = memfd_create("ps4-direct-memory", 0);
        if (fd_ < 0 || ftruncate(fd_, static_cast<off_t>(kDirectMemorySize)) != 0) {
            throw std::runtime_error("cannot create the direct-memory pool");
        }
    }
    void* map(uint64_t offset, uint64_t len, uint64_t at) {
        void* p = mmap(reinterpret_cast<void*>(at), len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd_,
                       static_cast<off_t>(offset));
        return p == MAP_FAILED ? nullptr : p;
    }
    static void unmap(uint64_t at, uint64_t len) { munmap(reinterpret_cast<void*>(at), len); }

private:
    int fd_ = -1;
};

void* host_map_private(uint64_t len, uint64_t at) {
    void* p = mmap(reinterpret_cast<void*>(at), len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}
void host_unmap_private(uint64_t at, uint64_t len) { munmap(reinterpret_cast<void*>(at), len); }

bool host_reserve(uint64_t len, uint64_t at) {
    void* p = mmap(reinterpret_cast<void*>(at), len, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    return p != MAP_FAILED;
}
void host_release(uint64_t at, uint64_t len) {
    guest_watch::forget(at, at + len);
    munmap(reinterpret_cast<void*>(at), len);
}
bool host_commit(uint64_t at, uint64_t len) {
    void* p = mmap(reinterpret_cast<void*>(at), len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    return p != MAP_FAILED;
}
void host_decommit(uint64_t at, uint64_t len) {
    guest_watch::forget(at, at + len);
    mmap(reinterpret_cast<void*>(at), len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
}

void host_set_protect(uint64_t at, uint64_t len, int32_t prot, bool executable_ok) {
    guest_watch::forget(at, at + len);
    if (mprotect(reinterpret_cast<void*>(at), len, host_protect(prot, executable_ok)) != 0) {
        throw std::runtime_error("mprotect failed at " + hex(at));
    }
}
#endif

// ---- Bookkeeping -----------------------------------------------------------------------
struct Allocation {
    uint64_t length;
    int32_t memory_type;
};

enum class Kind { Direct, Flexible, Reserved };

/// One host mapping (a direct view or a private allocation) and the protection ranges
/// inside it (split by mprotect).
struct Mapping {
    uint64_t length = 0;
    Kind kind = Kind::Direct;
    uint64_t phys = 0;  // Direct: physical offset of the first byte
    std::string name;   // from sceKernelMapNamed*Memory
    // Reserved pieces and flexible memory committed inside a reservation belong to one host
    // region [host_base, host_base + host_len); other mappings are their own region.
    bool in_reserve = false;  // Flexible: committed inside a reserved host region
    // Direct views and reserved pieces inside a placeholder region (host_base / host_len):
    // 16 KiB-granular direct mappings (see map_in_placeholders).
    bool placeholder = false;
    uint64_t host_base = 0;
    uint64_t host_len = 0;
    std::map<uint64_t, std::pair<uint64_t, int32_t>> prot;  // start -> (end, prot)
    // Memory types set by sceKernelMtypeprotect (start -> (end, type)); elsewhere the type is
    // the direct allocation's (flexible memory: 0).
    std::map<uint64_t, std::pair<uint64_t, int32_t>> mtype;
};

/// Sets [p, stop) of a range map (start -> (end, value)) to `value`, splitting what it cuts.
void assign_range(std::map<uint64_t, std::pair<uint64_t, int32_t>>& ranges, uint64_t p, uint64_t stop,
                  int32_t value) {
    for (uint64_t cut : {p, stop}) {
        auto r = ranges.upper_bound(cut);
        if (r == ranges.begin()) continue;
        --r;
        if (r->first < cut && cut < r->second.first) {
            ranges[cut] = {r->second.first, r->second.second};
            r->second.first = cut;
        }
    }
    for (auto r = ranges.lower_bound(p); r != ranges.end() && r->first < stop;) r = ranges.erase(r);
    ranges[p] = {stop, value};
}

struct State {
    std::mutex lock;
    PhysicalPool* pool = nullptr;  // created on first direct-memory use
    std::map<uint64_t, Allocation> allocations;  // physical offset -> allocation
    std::map<uint64_t, Mapping> mappings;        // guest address -> mapping
    std::map<uint64_t, uint64_t> placeholder_regions;  // host placeholder regions: base -> length
};

State& state() {
    static State s;
    return s;
}

PhysicalPool& pool(State& s) {
    if (s.pool == nullptr) s.pool = new PhysicalPool;  // lives for the whole process
    return *s.pool;
}

/// The mapping containing `addr`, or end().
std::map<uint64_t, Mapping>::iterator mapping_at(State& s, uint64_t addr) {
    auto it = s.mappings.upper_bound(addr);
    if (it == s.mappings.begin()) return s.mappings.end();
    --it;
    return addr < it->first + it->second.length ? it : s.mappings.end();
}

bool overlaps_mapping(State& s, uint64_t addr, uint64_t len, uint64_t* skip_to) {
    auto it = s.mappings.lower_bound(addr);
    if (it != s.mappings.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second.length > addr) {
            *skip_to = prev->first + prev->second.length;
            return true;
        }
    }
    if (it != s.mappings.end() && it->first < addr + len) {
        *skip_to = it->first + it->second.length;
        return true;
    }
    return false;
}

/// Lowest free, `align`-aligned guest range of `len` bytes in the arena.
uint64_t find_free(State& s, uint64_t len, uint64_t align) {
    uint64_t addr = align_up(kArenaBase, align);
    while (addr + len <= kArenaEnd) {
        uint64_t next = 0;
        if (overlaps_mapping(s, addr, len, &next) || !host_range_free(addr, len, &next)) {
            addr = align_up(std::max(next, addr + align), align);
            continue;
        }
        return addr;
    }
    return 0;
}

uint64_t map_alignment(uint64_t requested, uint64_t minimum) {
    if (requested == 0) return minimum;
    if (!is_pow2(requested) || requested % kPage != 0) return 0;
    return std::max(requested, minimum);
}

void record(State& s, uint64_t addr, uint64_t len, Kind kind, uint64_t phys, int32_t prot) {
    Mapping m;
    m.length = len;
    m.kind = kind;
    m.phys = phys;
    m.prot[addr] = {addr + len, prot};
    m.host_base = addr;
    m.host_len = len;
    s.mappings[addr] = std::move(m);
}

/// A piece of a reserved host region (Reserved, or flexible memory committed inside it).
void record_piece(State& s, uint64_t addr, uint64_t len, Kind kind, int32_t prot, const Mapping& region,
                  const std::string& name) {
    record(s, addr, len, kind, 0, prot);
    Mapping& m = s.mappings[addr];
    m.in_reserve = kind == Kind::Flexible;
    m.host_base = region.host_base;
    m.host_len = region.host_len;
    m.name = name;
}

/// The reserved piece that contains all of [at, at+len), or end().
std::map<uint64_t, Mapping>::iterator reserved_piece(State& s, uint64_t at, uint64_t len) {
    auto it = mapping_at(s, at);
    if (it == s.mappings.end() || it->second.kind != Kind::Reserved || at + len > it->first + it->second.length) {
        return s.mappings.end();
    }
    return it;
}

/// The placeholder region holding all of [at, at+len), or end().
std::map<uint64_t, uint64_t>::iterator placeholder_region(State& s, uint64_t at, uint64_t len) {
    auto r = s.placeholder_regions.upper_bound(at);
    if (r == s.placeholder_regions.begin()) return s.placeholder_regions.end();
    --r;
    return at + len <= r->first + r->second ? r : s.placeholder_regions.end();
}

/// Releases a placeholder region once nothing in it is recorded any more.
void release_placeholder_region_if_empty(State& s, uint64_t base) {
#if defined(_WIN32)
    const auto r = s.placeholder_regions.find(base);
    if (r == s.placeholder_regions.end()) return;
    auto e = s.mappings.lower_bound(base);
    if (e != s.mappings.begin()) {
        auto prev = std::prev(e);
        if (prev->first + prev->second.length > base) return;
    }
    if (e != s.mappings.end() && e->first < base + r->second) return;
    host_release_placeholders(base, r->second);
    s.placeholder_regions.erase(r);
#else
    (void)s;
    (void)base;
#endif
}

void unmap_whole(State& s, std::map<uint64_t, Mapping>::iterator it) {
    guest_watch::forget(it->first, it->first + it->second.length);
    const bool placeholder = it->second.placeholder;
    const uint64_t region = it->second.host_base;
#if defined(_WIN32)
    if (placeholder) PhysicalPool::unmap_to_placeholder(it->first);
    else
#endif
    if (it->second.kind == Kind::Direct) PhysicalPool::unmap(it->first, it->second.length);
    else host_unmap_private(it->first, it->second.length);
    s.mappings.erase(it);
    if (placeholder) release_placeholder_region_if_empty(s, region);
}

/// For a direct-memory view: if [at, at+len) (64 KiB aligned) lies inside one reserved piece,
/// releases its host region, reserves the parts on either side of the hole again and returns
/// true (the hole is then free host address space).
bool carve_reservation(State& s, uint64_t at, uint64_t len) {
    auto it = reserved_piece(s, at, len);
    if (it == s.mappings.end()) return false;
    const uint64_t base = it->second.host_base, region_end = base + it->second.host_len;
    for (auto e = s.mappings.lower_bound(base); e != s.mappings.end() && e->first < region_end; ++e) {
        if (e->second.kind != Kind::Reserved) {
            throw std::runtime_error("direct memory at " + hex(at) + " inside a reserved range that already holds "
                                     "flexible memory at " + hex(e->first) + " is not supported yet");
        }
    }
    const Mapping piece = it->second;
    const uint64_t pstart = it->first, pend = it->first + piece.length;
    host_release(base, region_end - base);
    s.mappings.erase(it);
    if (pstart < at) record_piece(s, pstart, at - pstart, Kind::Reserved, 0, piece, piece.name);
    if (at + len < pend) record_piece(s, at + len, pend - at - len, Kind::Reserved, 0, piece, piece.name);
    for (auto [a, b] : {std::pair{base, at}, std::pair{at + len, region_end}}) {
        if (a == b) continue;
        if (!host_reserve(b - a, a)) {
            throw std::runtime_error("reserved range: the host took " + hex(a) + ".." + hex(b) +
                                     " while a mapping was carved out of it");
        }
        for (auto e = s.mappings.lower_bound(a); e != s.mappings.end() && e->first < b; ++e) {
            e->second.host_base = a;
            e->second.host_len = b - a;
        }
    }
    return true;
}

/// For flexible memory: if [at, at+len) (page aligned) lies inside one reserved piece, commits
/// it in place and returns true.
bool commit_in_reservation(State& s, uint64_t at, uint64_t len, int32_t protection) {
    auto it = reserved_piece(s, at, len);
    if (it == s.mappings.end()) return false;
    if (!host_commit(at, len)) throw std::runtime_error("cannot commit flexible memory at " + hex(at));
    try {
        host_set_protect(at, len, protection, true);
    } catch (...) {
        host_decommit(at, len);
        throw;
    }
    const Mapping piece = it->second;
    const uint64_t pstart = it->first, pend = it->first + piece.length;
    s.mappings.erase(it);
    if (pstart < at) record_piece(s, pstart, at - pstart, Kind::Reserved, 0, piece, piece.name);
    record_piece(s, at, len, Kind::Flexible, protection, piece, "");
    if (at + len < pend) record_piece(s, at + len, pend - at - len, Kind::Reserved, 0, piece, piece.name);
    return true;
}

#if defined(_WIN32)
/// A direct mapping of physical [phys, phys+len) at [at, at+len) where the host's 64 KiB view
/// granularity does not fit (God of War maps 16 KiB-aligned physical pages into 256 KiB slots of
/// its PRT aperture). The 64 KiB hull of the target becomes a placeholder region, carved out of
/// a reserved range (its other parts stay reserved pieces) or taken from free address space; the
/// view replaces exactly [at, at+len) of it. Returns 0 or kENOMEM (fixed + no-overwrite, or the
/// host refuses); other conflicts throw.
int32_t map_in_placeholders(State& s, uint64_t at, uint64_t len, uint64_t phys, int32_t protection, bool no_overwrite) {
    if (placeholder_api() == nullptr) {
        throw std::runtime_error("sceKernelMapDirectMemory: physical offset " + hex(phys) + " or address " + hex(at) +
                                 " is not 64 KiB aligned, and this host has no placeholder views (Windows 10 1803+)");
    }
    const uint64_t hull = at / kHostGranule * kHostGranule;
    const uint64_t hull_end = align_up(at + len, kHostGranule);
    auto region = placeholder_region(s, at, len);
    if (region == s.placeholder_regions.end()) {
        for (const auto& [b, l] : s.placeholder_regions) {
            if (b < hull_end && hull < b + l) {
                throw std::runtime_error("sceKernelMapDirectMemory: " + hex(at) + ".." + hex(at + len) +
                                         " straddles placeholder region " + hex(b) + " (not supported yet)");
            }
        }
        const bool from_reserve = reserved_piece(s, hull, hull_end - hull) != s.mappings.end();
        const Mapping piece = from_reserve ? mapping_at(s, hull)->second : Mapping{};
        if (from_reserve) {
            carve_reservation(s, hull, hull_end - hull);
        } else {
            uint64_t next = 0;
            if (overlaps_mapping(s, hull, hull_end - hull, &next)) {
                if (no_overwrite) return kENOMEM;
                throw std::runtime_error("sceKernelMapDirectMemory: replacing an existing mapping at " + hex(at) +
                                         " is not supported yet");
            }
        }
        if (!host_reserve_placeholder(hull, hull_end - hull)) {
            if (from_reserve) throw std::runtime_error("the host took " + hex(hull) + " while a reservation was carved");
            return kENOMEM;
        }
        region = s.placeholder_regions.emplace(hull, hull_end - hull).first;
        if (from_reserve) {  // the hull's other parts are still reserved address space
            Mapping p = piece;
            p.host_base = hull;
            p.host_len = hull_end - hull;
            p.placeholder = true;
            if (hull < at) record_piece(s, hull, at - hull, Kind::Reserved, 0, p, piece.name);
            if (at + len < hull_end) record_piece(s, at + len, hull_end - at - len, Kind::Reserved, 0, p, piece.name);
            for (uint64_t a : {hull, at + len}) {
                auto e = s.mappings.find(a);
                if (e != s.mappings.end()) e->second.placeholder = true;
            }
        }
    } else {
        // Inside a region: only reserved pieces (or nothing) may be there; take the target out.
        for (auto e = s.mappings.lower_bound(region->first); e != s.mappings.end() && e->first < region->first + region->second;
             ++e) {
            if (e->first < at + len && at < e->first + e->second.length && e->second.kind != Kind::Reserved) {
                if (no_overwrite) return kENOMEM;
                throw std::runtime_error("sceKernelMapDirectMemory: replacing an existing mapping at " + hex(at) +
                                         " is not supported yet");
            }
        }
        auto e = mapping_at(s, at);
        if (e != s.mappings.end() && e->second.kind == Kind::Reserved) {
            const Mapping piece = e->second;
            const uint64_t pstart = e->first, pend = e->first + piece.length;
            if (at + len > pend) throw std::runtime_error("sceKernelMapDirectMemory: " + hex(at) + " spans reserved pieces");
            s.mappings.erase(e);
            if (pstart < at) record_piece(s, pstart, at - pstart, Kind::Reserved, 0, piece, piece.name);
            if (at + len < pend) record_piece(s, at + len, pend - at - len, Kind::Reserved, 0, piece, piece.name);
            for (uint64_t a : {pstart, at + len}) {
                auto f = s.mappings.find(a);
                if (f != s.mappings.end() && f->second.kind == Kind::Reserved) f->second.placeholder = true;
            }
        }
    }
    split_placeholder_at(at);
    if (at + len < region->first + region->second) split_placeholder_at(at + len);
    if (pool(s).map_into_placeholder(phys, len, at) == nullptr) {
        throw std::runtime_error("sceKernelMapDirectMemory: the host refused a placeholder view at " + hex(at) +
                                 " (error " + std::to_string(GetLastError()) + ")");
    }
    try {
        host_set_protect(at, len, protection, false);
    } catch (...) {
        PhysicalPool::unmap_to_placeholder(at);
        throw;
    }
    record(s, at, len, Kind::Direct, phys, protection);
    Mapping& m = s.mappings[at];
    m.placeholder = true;
    m.host_base = region->first;
    m.host_len = region->second;
    return 0;
}
#endif

void name_mapping(uint64_t at, const char* name) {
    if (name == nullptr) return;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    auto it = s.mappings.find(at);
    if (it != s.mappings.end()) it->second.name.assign(name, strnlen(name, 31));
}

constexpr int32_t kKnownMapFlags = kMapFlagShared | kMapFlagFixed | kMapFlagNoOverwrite | kMapFlagNoCoalesce;

}  // namespace

// Whether [at, at + len) lies in one guest mapping the CPU may write, whose bytes are seen
// through no other address (direct memory mapped twice aliases): what guest_watch may watch.
bool guest_single_view(uint64_t at, uint64_t len) {
    if (len == 0) return false;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    auto it = mapping_at(s, at);
    if (it == s.mappings.end() || at + len > it->first + it->second.length) return false;
    const Mapping& m = it->second;
    // Every protection range overlapping it allows CPU writes.
    auto r = m.prot.upper_bound(at);
    if (r != m.prot.begin()) --r;
    for (; r != m.prot.end() && r->first < at + len; ++r) {
        if (r->second.first > at && (r->second.second & kProtCpuWrite) == 0) return false;
    }
    if (m.kind != Kind::Direct) return true;
    const uint64_t p0 = m.phys + (at - it->first), p1 = p0 + len;
    for (const auto& [addr, other] : s.mappings) {
        if (addr == it->first || other.kind != Kind::Direct) continue;
        if (other.phys < p1 && p0 < other.phys + other.length) return false;
    }
    return true;
}

// ---- Direct memory ----------------------------------------------------------------------

uint64_t sceKernelGetDirectMemorySize() { return kDirectMemorySize; }

int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length, size_t alignment,
                                      int32_t memory_type, int64_t* phys_addr_out) {
    if (phys_addr_out == nullptr || length == 0 || length % kPage != 0 || search_start < 0 ||
        search_end <= search_start || static_cast<uint64_t>(search_end) > kDirectMemorySize ||
        (alignment != 0 && (!is_pow2(alignment) || alignment % kPage != 0)) || memory_type < 0) {
        return sce(kEINVAL);
    }
    // Physical offsets are host-view aligned so every allocation can be mapped on its own.
    const uint64_t align = std::max<uint64_t>(alignment, kHostGranule);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    uint64_t at = align_up(static_cast<uint64_t>(search_start), align);
    for (auto it = s.allocations.begin(); it != s.allocations.end() && at + length <= static_cast<uint64_t>(search_end);
         ++it) {
        if (it->first + it->second.length <= at) continue;
        if (it->first >= at + length) break;
        at = align_up(it->first + it->second.length, align);
    }
    if (at + length > static_cast<uint64_t>(search_end)) return sce(kEAGAIN);
    s.allocations[at] = {length, memory_type};
    *phys_addr_out = static_cast<int64_t>(at);
    return PS4_OK;
}

int32_t sceKernelMapDirectMemory(void** address, size_t length, int32_t protection, int32_t flags,
                                 int64_t direct_memory_start, size_t alignment) {
    if (address == nullptr || length == 0 || length % kPage != 0 || direct_memory_start < 0 ||
        direct_memory_start % static_cast<int64_t>(kPage) != 0 || (flags & ~kKnownMapFlags) != 0) {
        return sce(kEINVAL);
    }
    const uint64_t phys = static_cast<uint64_t>(direct_memory_start);
    const uint64_t align = map_alignment(alignment, kHostGranule);
    if (align == 0) return sce(kEINVAL);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);

    // The whole physical range must be allocated.
    for (uint64_t p = phys; p < phys + length;) {
        auto it = s.allocations.upper_bound(p);
        if (it == s.allocations.begin() || p >= std::prev(it)->first + std::prev(it)->second.length) {
            throw std::runtime_error("sceKernelMapDirectMemory: physical " + hex(p) + " is not allocated");
        }
        --it;
        p = it->first + it->second.length;
    }
    uint64_t at = reinterpret_cast<uint64_t>(*address);
    // Offsets or addresses off the host's 64 KiB view granularity (and anything inside a
    // placeholder region) go through placeholder views (map_in_placeholders).
    const bool fine_grained = phys % kHostGranule != 0 || ((flags & kMapFlagFixed) && at % kHostGranule != 0) ||
                              ((flags & kMapFlagFixed) && placeholder_region(s, at, length) != s.placeholder_regions.end());
    if (fine_grained) {
#if defined(_WIN32)
        if ((flags & kMapFlagFixed) == 0) {
            at = find_free(s, align_up(length, kHostGranule), align);
            if (at == 0) return sce(kENOMEM);
        }
        const int32_t err = map_in_placeholders(s, at, length, phys, protection, (flags & kMapFlagNoOverwrite) != 0);
        if (err != 0) return sce(err);
        *address = reinterpret_cast<void*>(at);
        return PS4_OK;
#else
        throw std::runtime_error("sceKernelMapDirectMemory: physical offset " + hex(phys) +
                                 " is not 64 KiB aligned (host view granularity)");
#endif
    }

    const uint64_t len = align_up(length, kHostGranule);  // the host view covers whole granules
    if (flags & kMapFlagFixed) {
        uint64_t next = 0;
        if (overlaps_mapping(s, at, len, &next) && !carve_reservation(s, at, len)) {
            if (flags & kMapFlagNoOverwrite) return sce(kENOMEM);
            throw std::runtime_error("sceKernelMapDirectMemory: replacing an existing mapping at " + hex(at) +
                                     " is not supported yet");
        }
    } else {
        at = find_free(s, len, align);
        if (at == 0) return sce(kENOMEM);
    }
    if (pool(s).map(phys, len, at) == nullptr) {
        if (flags & kMapFlagFixed) return sce(kENOMEM);
        throw std::runtime_error("sceKernelMapDirectMemory: host refused a free range at " + hex(at));
    }
    try {
        host_set_protect(at, len, protection, false);
    } catch (...) {
        PhysicalPool::unmap(at, len);
        throw;
    }
    record(s, at, len, Kind::Direct, phys, protection);
    *address = reinterpret_cast<void*>(at);
    return PS4_OK;
}

namespace {
int32_t release_direct(int64_t start, size_t length, bool checked) {
    if (start < 0 || length == 0 || start % static_cast<int64_t>(kPage) != 0 || length % kPage != 0) {
        return sce(kEINVAL);
    }
    const uint64_t begin = static_cast<uint64_t>(start), end = begin + length;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    if (checked) {  // every byte of the range must be allocated
        for (uint64_t p = begin; p < end;) {
            auto it = s.allocations.upper_bound(p);
            if (it == s.allocations.begin() || p >= std::prev(it)->first + std::prev(it)->second.length) {
                throw std::runtime_error("sceKernelCheckedReleaseDirectMemory: physical " + hex(p) +
                                         " in the range is not allocated");
            }
            p = std::prev(it)->first + std::prev(it)->second.length;
        }
    }
    // Only whole allocations: splitting one is not modelled yet.
    std::vector<uint64_t> doomed;
    for (auto it = s.allocations.lower_bound(begin); it != s.allocations.end() && it->first < end; ++it) {
        if (it->first + it->second.length > end) {
            throw std::runtime_error("sceKernelReleaseDirectMemory: releasing part of the allocation at " +
                                     hex(it->first) + " is not supported yet");
        }
        doomed.push_back(it->first);
    }
    if (auto it = s.allocations.lower_bound(begin); it != s.allocations.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second.length > begin) {
            throw std::runtime_error("sceKernelReleaseDirectMemory: releasing part of the allocation at " +
                                     hex(prev->first) + " is not supported yet");
        }
    }
    if (doomed.empty()) {
        throw std::runtime_error("sceKernelReleaseDirectMemory: nothing is allocated at " + hex(begin));
    }
    // Released memory is unmapped too.
    for (auto it = s.mappings.begin(); it != s.mappings.end();) {
        const Mapping& m = it->second;
        const bool hit = m.kind == Kind::Direct && m.phys < end && m.phys + m.length > begin;
        if (!hit) {
            ++it;
            continue;
        }
        if (m.phys < begin || m.phys + m.length > end) {
            throw std::runtime_error("sceKernelReleaseDirectMemory: a mapping at " + hex(it->first) +
                                     " covers memory outside the released range");
        }
        auto victim = it++;
        unmap_whole(s, victim);
    }
    for (uint64_t off : doomed) s.allocations.erase(off);
    return PS4_OK;
}
}  // namespace

int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length) { return release_direct(start, length, false); }

int32_t sceKernelCheckedReleaseDirectMemory(int64_t start, size_t length) {
    return release_direct(start, length, true);
}

// ---- Flexible memory --------------------------------------------------------------------

int32_t sceKernelMapNamedDirectMemory(void** address, size_t length, int32_t protection, int32_t flags,
                                      int64_t direct_memory_start, size_t alignment, const char* name) {
    const int32_t rc = sceKernelMapDirectMemory(address, length, protection, flags, direct_memory_start, alignment);
    if (rc == PS4_OK) name_mapping(reinterpret_cast<uint64_t>(*address), name);
    return rc;
}

int32_t sceKernelMapNamedFlexibleMemory(void** address, size_t length, int32_t protection, int32_t flags,
                                        const char* name) {
    if (address == nullptr || length == 0 || length % kPage != 0 || (flags & ~kKnownMapFlags) != 0) {
        return sce(kEINVAL);
    }
    const uint64_t len = align_up(length, kHostGranule);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    uint64_t at = reinterpret_cast<uint64_t>(*address);
    if ((flags & kMapFlagFixed) && at % kPage == 0 && commit_in_reservation(s, at, align_up(length, kPage), protection)) {
        if (name != nullptr) s.mappings[at].name.assign(name, strnlen(name, 31));
        return PS4_OK;  // *address already holds `at`
    }
    if (flags & kMapFlagFixed) {
        uint64_t next = 0;
        if (at % kHostGranule != 0 || overlaps_mapping(s, at, len, &next)) {
            if (flags & kMapFlagNoOverwrite) return sce(kENOMEM);
            throw std::runtime_error("sceKernelMapNamedFlexibleMemory: fixed mapping at " + hex(at) +
                                     " is not supported (unaligned or replacing)");
        }
    } else {
        at = find_free(s, len, kHostGranule);
        if (at == 0) return sce(kENOMEM);
    }
    if (host_map_private(len, at) == nullptr) return sce(kENOMEM);
    try {
        host_set_protect(at, len, protection, true);
    } catch (...) {
        host_unmap_private(at, len);
        throw;
    }
    record(s, at, len, Kind::Flexible, 0, protection);
    if (name != nullptr) s.mappings[at].name.assign(name, strnlen(name, 31));
    *address = reinterpret_cast<void*>(at);
    return PS4_OK;
}

int32_t sceKernelReserveVirtualRange(void** address, size_t length, int32_t flags, size_t alignment) {
    if (address == nullptr || length == 0 || length % kPage != 0 || (flags & ~kKnownMapFlags) != 0) {
        return sce(kEINVAL);
    }
    const uint64_t align = map_alignment(alignment, kHostGranule);
    if (align == 0) return sce(kEINVAL);
    const uint64_t len = align_up(length, kHostGranule);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    uint64_t at = reinterpret_cast<uint64_t>(*address);
    if (flags & kMapFlagFixed) {
        uint64_t next = 0;
        if (at % kHostGranule != 0 || overlaps_mapping(s, at, len, &next)) {
            if (flags & kMapFlagNoOverwrite) return sce(kENOMEM);
            throw std::runtime_error("sceKernelReserveVirtualRange: fixed range at " + hex(at) +
                                     " is not supported (unaligned or replacing)");
        }
        if (!host_reserve(len, at)) return sce(kENOMEM);
    } else {
        // The hint is taken when that range is free (as FreeBSD mmap does): titles place GPU
        // apertures at the address they asked for.
        uint64_t next = 0;
        const bool hint_ok = at != 0 && at % align == 0 && at >= kArenaBase && at + len <= kArenaEnd &&
                             !overlaps_mapping(s, at, len, &next) && host_reserve(len, at);
        if (!hint_ok) {
            at = find_free(s, len, align);
            if (at == 0) return sce(kENOMEM);
            if (!host_reserve(len, at)) {
                throw std::runtime_error("sceKernelReserveVirtualRange: host refused a free range at " + hex(at));
            }
        }
    }
    record(s, at, len, Kind::Reserved, 0, 0);
    *address = reinterpret_cast<void*>(at);
    return PS4_OK;
}

int32_t sceKernelSetVirtualRangeName(const void* address, size_t length, const char* name) {
    if (name == nullptr || length == 0) return sce(kEINVAL);
    const uint64_t begin = reinterpret_cast<uint64_t>(address);
    const uint64_t end = begin + length;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    auto it = mapping_at(s, begin);
    if (it == s.mappings.end()) it = s.mappings.lower_bound(begin);
    if (it == s.mappings.end() || it->first >= end) {
        throw std::runtime_error("sceKernelSetVirtualRangeName: nothing is mapped or reserved at " + hex(begin));
    }
    for (; it != s.mappings.end() && it->first < end; ++it) it->second.name.assign(name, strnlen(name, 31));
    return PS4_OK;
}

namespace {
struct PrtAperture {
    uint64_t base = 0;
    uint64_t size = 0;
};
std::mutex g_prt_lock;
PrtAperture g_prt[kPrtApertureCount];

void check_aperture_index(const char* fn, int32_t index) {
    if (index < 0 || index >= kPrtApertureCount) {
        throw std::runtime_error(std::string(fn) + ": aperture index " + std::to_string(index) +
                                 " (PS4 GPUs have " + std::to_string(kPrtApertureCount) + ")");
    }
}
}  // namespace

int32_t sceKernelSetPrtAperture(int32_t index, void* address, size_t size) {
    check_aperture_index("sceKernelSetPrtAperture", index);
    const std::lock_guard<std::mutex> guard(g_prt_lock);
    g_prt[index] = {reinterpret_cast<uint64_t>(address), size};
    return PS4_OK;
}

int32_t sceKernelGetPrtAperture(int32_t index, void** address, size_t* size) {
    check_aperture_index("sceKernelGetPrtAperture", index);
    if (address == nullptr || size == nullptr) return sce(kEINVAL);
    const std::lock_guard<std::mutex> guard(g_prt_lock);
    *address = reinterpret_cast<void*>(g_prt[index].base);
    *size = g_prt[index].size;
    return PS4_OK;
}

int32_t sceKernelGetDirectMemoryType(int64_t start, int32_t* memory_type, int64_t* region_start, int64_t* region_end) {
    if (memory_type == nullptr || region_start == nullptr || region_end == nullptr) return sce(kEINVAL);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    auto it = start < 0 ? s.allocations.end() : s.allocations.upper_bound(static_cast<uint64_t>(start));
    if (start < 0 || it == s.allocations.begin() ||
        static_cast<uint64_t>(start) >= std::prev(it)->first + std::prev(it)->second.length) {
        throw std::runtime_error("sceKernelGetDirectMemoryType: physical " + hex(static_cast<uint64_t>(start)) +
                                 " is not allocated");
    }
    --it;
    *memory_type = it->second.memory_type;
    *region_start = static_cast<int64_t>(it->first);
    *region_end = static_cast<int64_t>(it->first + it->second.length);
    return PS4_OK;
}

int32_t sceKernelGetPageTableStats(int32_t* cpu_total, int32_t* cpu_available, int32_t* gpu_total,
                                   int32_t* gpu_available) {
    if (cpu_total == nullptr || cpu_available == nullptr || gpu_total == nullptr || gpu_available == nullptr) {
        return sce(kEINVAL);
    }
    *cpu_total = *cpu_available = kPageTablePoolUnlimited;
    *gpu_total = *gpu_available = kPageTablePoolUnlimited;
    return PS4_OK;
}

int32_t sceKernelVirtualQuery(const void* address, int32_t flags, SceKernelVirtualQueryInfo* info, size_t info_size) {
    if (info == nullptr || (flags & ~kVirtualQueryFindNext) != 0) return sce(kEINVAL);
    const uint64_t addr = reinterpret_cast<uint64_t>(address);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    auto it = mapping_at(s, addr);
    if (it == s.mappings.end()) {
        // The executable's own segments (image_map.hpp); with FindNext, whichever of the next
        // section and the next mapping comes first.
        const bool find_next = (flags & kVirtualQueryFindNext) != 0;
        const auto next = find_next ? s.mappings.upper_bound(addr) : s.mappings.end();
        const auto section = image_map::section_at(addr, find_next);
        if (section.has_value() && (next == s.mappings.end() || section->start < next->first)) {
            SceKernelVirtualQueryInfo out{};
            out.start = reinterpret_cast<void*>(section->start);
            out.end = reinterpret_cast<void*>(section->end);
            out.protection = section->protection;
            out.is_committed = 1;
            std::memcpy(info, &out, std::min(info_size, sizeof out));
            return PS4_OK;
        }
        if (!find_next || next == s.mappings.end()) return sce(kEACCES);
        it = next;
    }
    const Mapping& m = it->second;
    const uint64_t at = std::max(addr, it->first);  // the queried byte, or the next mapping's first
    auto range = m.prot.upper_bound(at);
    --range;  // protection ranges tile the mapping, so one starts at or below `at`
    uint64_t start = range->first, stop = range->second.first;
    // A memory type set by sceKernelMtypeprotect splits the range too.
    bool typed = false;
    int32_t type = 0;
    auto t = m.mtype.upper_bound(at);
    if (t != m.mtype.end()) stop = std::min(stop, t->first);
    if (t != m.mtype.begin()) {
        const auto& prev = *std::prev(t);
        if (at < prev.second.first) {
            typed = true;
            type = prev.second.second;
            start = std::max(start, prev.first);
            stop = std::min(stop, prev.second.first);
        } else {
            start = std::max(start, prev.second.first);
        }
    }
    SceKernelVirtualQueryInfo out{};
    out.start = reinterpret_cast<void*>(start);
    out.end = reinterpret_cast<void*>(stop);
    out.protection = range->second.second;
    out.is_committed = m.kind != Kind::Reserved;
    if (typed) out.memory_type = type;
    if (m.kind == Kind::Direct) {
        const uint64_t phys = m.phys + (start - it->first);
        out.offset = static_cast<int64_t>(phys);
        out.is_direct = 1;
        auto alloc = s.allocations.upper_bound(phys);
        if (!typed && alloc != s.allocations.begin()) out.memory_type = std::prev(alloc)->second.memory_type;
    } else if (m.kind == Kind::Flexible) {
        out.is_flexible = 1;
    }
    std::memcpy(out.name, m.name.c_str(), m.name.size() + 1);
    std::memcpy(info, &out, std::min(info_size, sizeof out));
    return PS4_OK;
}

namespace {
/// Unmaps every mapping or reserved piece in [address, address+length) (see sceKernelMunmap).
/// flexible_only: every piece must be flexible memory (sceKernelReleaseFlexibleMemory).
int32_t unmap_range(const char* fn, void* address, size_t length, bool flexible_only) {
    const uint64_t at = reinterpret_cast<uint64_t>(address);
    if (length == 0 || at % kPage != 0) return sce(kEINVAL);
    const uint64_t end = at + align_up(length, kPage);
    const uint64_t slack = align_up(end, kHostGranule);  // host-granular mappings round up to here
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    // Every mapping the range touches must lie inside it (nothing mapped there: POSIX success).
    std::vector<uint64_t> hit;
    auto it = mapping_at(s, at);
    if (it == s.mappings.end()) it = s.mappings.lower_bound(at);
    for (; it != s.mappings.end() && it->first < end; ++it) {
        if (it->first < at || it->first + it->second.length > slack) {
            throw std::runtime_error(std::string(fn) + ": unmapping " + hex(at) + ".." + hex(end) +
                                     " covers only part of the mapping at " + hex(it->first) + " (" +
                                     hex(it->second.length) + " bytes; not supported yet)");
        }
        if (flexible_only && it->second.kind != Kind::Flexible) {
            throw std::runtime_error(std::string(fn) + ": " + hex(it->first) +
                                     " is not flexible memory (direct memory or a reserved range)");
        }
        hit.push_back(it->first);
    }
    std::map<uint64_t, uint64_t> regions;  // host regions that lost pieces: base -> length
    for (uint64_t a : hit) {
        auto e = s.mappings.find(a);
        Mapping& m = e->second;
        if (m.kind != Kind::Reserved && !m.in_reserve) {
            unmap_whole(s, e);
            continue;
        }
        if (m.in_reserve) host_decommit(a, m.length);
        if (m.placeholder) {  // a reserved piece of a placeholder region
            const uint64_t region = m.host_base;
            s.mappings.erase(e);
            release_placeholder_region_if_empty(s, region);
            continue;
        }
        regions[m.host_base] = m.host_len;
        s.mappings.erase(e);
    }
    for (auto [base, len] : regions) {
        auto e = s.mappings.lower_bound(base);
        const bool empty = e == s.mappings.end() || e->first >= base + len;
        if (empty) host_release(base, len);  // the last piece is gone
    }
    return PS4_OK;
}
}  // namespace

int32_t sceKernelMunmap(void* address, size_t length) {
    return unmap_range("sceKernelMunmap", address, length, false);
}

int32_t sceKernelReleaseFlexibleMemory(void* address, size_t length) {
    return unmap_range("sceKernelReleaseFlexibleMemory", address, length, true);
}

int32_t sceKernelMapFlexibleMemory(void** address, size_t length, int32_t protection, int32_t flags) {
    return sceKernelMapNamedFlexibleMemory(address, length, protection, flags, nullptr);
}

// ---- Protection -------------------------------------------------------------------------

int32_t sceKernelMprotect(const void* address, size_t length, int32_t protection) {
    const uint64_t begin = reinterpret_cast<uint64_t>(address);
    if (begin % kPage != 0 || length == 0) return sce(kEINVAL);
    const uint64_t end = begin + align_up(length, kPage);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    // The range must be covered by mappings without holes.
    for (uint64_t p = begin; p < end;) {
        auto it = mapping_at(s, p);
        if (it == s.mappings.end()) return sce(kENOMEM);
        p = it->first + it->second.length;
    }
    for (uint64_t p = begin; p < end;) {
        auto it = mapping_at(s, p);
        Mapping& m = it->second;
        const uint64_t stop = std::min(end, it->first + m.length);
        host_set_protect(p, stop - p, protection, m.kind == Kind::Flexible);
        assign_range(m.prot, p, stop, protection);
        p = stop;
    }
    return PS4_OK;
}

int32_t sceKernelMtypeprotect(const void* address, size_t length, int32_t memory_type, int32_t protection) {
    if (memory_type < kMemoryTypeFirst || memory_type > kMemoryTypeLast) return sce(kEINVAL);
    const int32_t r = sceKernelMprotect(address, length, protection);
    if (r != PS4_OK) return r;
    const uint64_t begin = reinterpret_cast<uint64_t>(address);
    const uint64_t end = begin + align_up(length, kPage);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    for (uint64_t p = begin; p < end;) {
        auto it = mapping_at(s, p);
        if (it == s.mappings.end()) break;  // unmapped since: nothing left to type
        Mapping& m = it->second;
        const uint64_t stop = std::min(end, it->first + m.length);
        assign_range(m.mtype, p, stop, memory_type);
        p = stop;
    }
    return PS4_OK;
}

int32_t sceKernelQueryMemoryProtection(void* address, void** start, void** end, int32_t* protection) {
    const uint64_t at = reinterpret_cast<uint64_t>(address);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    auto it = mapping_at(s, at);
    if (it == s.mappings.end()) {
        throw std::runtime_error("sceKernelQueryMemoryProtection: " + hex(at) +
                                 " is not in a mapping made through libkernel (not modelled yet)");
    }
    auto r = std::prev(it->second.prot.upper_bound(at));
    if (start != nullptr) *start = reinterpret_cast<void*>(r->first);
    if (end != nullptr) *end = reinterpret_cast<void*>(r->second.first - 1);  // last byte
    if (protection != nullptr) *protection = r->second.second;
    return PS4_OK;
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------------------
namespace k = ps4::libkernel;

extern "C" {

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetDirectMemorySize(void) {
    return ps4::guest_call<&k::sceKernelGetDirectMemorySize>("sceKernelGetDirectMemorySize");
}
PS4_REGISTER_NID("pO96TwzOm5E", "sceKernelGetDirectMemorySize", sceKernelGetDirectMemorySize);

PS4_API int32_t PS4_SYSV_ABI sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                                           size_t alignment, int32_t memory_type,
                                                           int64_t* phys_addr_out) {
    return ps4::guest_call<&k::sceKernelAllocateDirectMemory>("sceKernelAllocateDirectMemory", search_start,
                                                              search_end, length, alignment, memory_type,
                                                              phys_addr_out);
}
PS4_REGISTER_NID("rTXw65xmLIA", "sceKernelAllocateDirectMemory", sceKernelAllocateDirectMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                                      int32_t flags, int64_t direct_memory_start, size_t alignment) {
    return ps4::guest_call<&k::sceKernelMapDirectMemory>("sceKernelMapDirectMemory", address, length, protection,
                                                         flags, direct_memory_start, alignment);
}
PS4_REGISTER_NID("L-Q3LEjIbgA", "sceKernelMapDirectMemory", sceKernelMapDirectMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelMapNamedDirectMemory(void** address, size_t length, int32_t protection,
                                                           int32_t flags, int64_t direct_memory_start,
                                                           size_t alignment, const char* name) {
    return ps4::guest_call<&k::sceKernelMapNamedDirectMemory>("sceKernelMapNamedDirectMemory", address, length,
                                                              protection, flags, direct_memory_start, alignment, name);
}
PS4_REGISTER_NID("NcaWUxfMNIQ", "sceKernelMapNamedDirectMemory", sceKernelMapNamedDirectMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelVirtualQuery(const void* address, int32_t flags,
                                                   k::SceKernelVirtualQueryInfo* info, size_t info_size) {
    return ps4::guest_call<&k::sceKernelVirtualQuery>("sceKernelVirtualQuery", address, flags, info, info_size);
}
PS4_REGISTER_NID("rVjRvHJ0X6c", "sceKernelVirtualQuery", sceKernelVirtualQuery);

PS4_API int32_t PS4_SYSV_ABI sceKernelGetPageTableStats(int32_t* cpu_total, int32_t* cpu_available, int32_t* gpu_total,
                                                        int32_t* gpu_available) {
    return ps4::guest_call<&k::sceKernelGetPageTableStats>("sceKernelGetPageTableStats", cpu_total, cpu_available,
                                                           gpu_total, gpu_available);
}
PS4_REGISTER_NID("tZ2yplY8MBY", "sceKernelGetPageTableStats", sceKernelGetPageTableStats);

PS4_API int32_t PS4_SYSV_ABI sceKernelGetDirectMemoryType(int64_t start, int32_t* memory_type, int64_t* region_start,
                                                          int64_t* region_end) {
    return ps4::guest_call<&k::sceKernelGetDirectMemoryType>("sceKernelGetDirectMemoryType", start, memory_type,
                                                             region_start, region_end);
}
PS4_REGISTER_NID("BC+OG5m9+bw", "sceKernelGetDirectMemoryType", sceKernelGetDirectMemoryType);

PS4_API int32_t PS4_SYSV_ABI sceKernelReserveVirtualRange(void** address, size_t length, int32_t flags,
                                                          size_t alignment) {
    return ps4::guest_call<&k::sceKernelReserveVirtualRange>("sceKernelReserveVirtualRange", address, length, flags,
                                                             alignment);
}
PS4_REGISTER_NID("7oxv3PPCumo", "sceKernelReserveVirtualRange", sceKernelReserveVirtualRange);

PS4_API int32_t PS4_SYSV_ABI sceKernelSetVirtualRangeName(const void* address, size_t length, const char* name) {
    return ps4::guest_call<&k::sceKernelSetVirtualRangeName>("sceKernelSetVirtualRangeName", address, length, name);
}
PS4_REGISTER_NID("DGMG3JshrZU", "sceKernelSetVirtualRangeName", sceKernelSetVirtualRangeName);

PS4_API int32_t PS4_SYSV_ABI sceKernelSetPrtAperture(int32_t index, void* address, size_t size) {
    return ps4::guest_call<&k::sceKernelSetPrtAperture>("sceKernelSetPrtAperture", index, address, size);
}
PS4_REGISTER_NID("BohYr-F7-is", "sceKernelSetPrtAperture", sceKernelSetPrtAperture);

PS4_API int32_t PS4_SYSV_ABI sceKernelGetPrtAperture(int32_t index, void** address, size_t* size) {
    return ps4::guest_call<&k::sceKernelGetPrtAperture>("sceKernelGetPrtAperture", index, address, size);
}
PS4_REGISTER_NID("L0v2Go5jOuM", "sceKernelGetPrtAperture", sceKernelGetPrtAperture);

PS4_API int32_t PS4_SYSV_ABI sceKernelCheckedReleaseDirectMemory(int64_t start, size_t length) {
    return ps4::guest_call<&k::sceKernelCheckedReleaseDirectMemory>("sceKernelCheckedReleaseDirectMemory", start,
                                                                    length);
}
PS4_REGISTER_NID("hwVSPCmp5tM", "sceKernelCheckedReleaseDirectMemory", sceKernelCheckedReleaseDirectMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelReleaseDirectMemory(int64_t start, size_t length) {
    return ps4::guest_call<&k::sceKernelReleaseDirectMemory>("sceKernelReleaseDirectMemory", start, length);
}
PS4_REGISTER_NID("MBuItvba6z8", "sceKernelReleaseDirectMemory", sceKernelReleaseDirectMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelMapNamedFlexibleMemory(void** address, size_t length, int32_t protection,
                                                             int32_t flags, const char* name) {
    return ps4::guest_call<&k::sceKernelMapNamedFlexibleMemory>("sceKernelMapNamedFlexibleMemory", address, length,
                                                                protection, flags, name);
}
PS4_REGISTER_NID("mL8NDH86iQI", "sceKernelMapNamedFlexibleMemory", sceKernelMapNamedFlexibleMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelMapFlexibleMemory(void** address, size_t length, int32_t protection,
                                                        int32_t flags) {
    return ps4::guest_call<&k::sceKernelMapFlexibleMemory>("sceKernelMapFlexibleMemory", address, length,
                                                           protection, flags);
}
PS4_REGISTER_NID("IWIBBdTHit4", "sceKernelMapFlexibleMemory", sceKernelMapFlexibleMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelReleaseFlexibleMemory(void* address, size_t length) {
    return ps4::guest_call<&k::sceKernelReleaseFlexibleMemory>("sceKernelReleaseFlexibleMemory", address, length);
}
PS4_REGISTER_NID("teiItL2boFw", "sceKernelReleaseFlexibleMemory", sceKernelReleaseFlexibleMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelMunmap(void* address, size_t length) {
    return ps4::guest_call<&k::sceKernelMunmap>("sceKernelMunmap", address, length);
}
PS4_REGISTER_NID("cQke9UuBQOk", "sceKernelMunmap", sceKernelMunmap);

PS4_API int32_t PS4_SYSV_ABI sceKernelMprotect(const void* address, size_t length, int32_t protection) {
    return ps4::guest_call<&k::sceKernelMprotect>("sceKernelMprotect", address, length, protection);
}
PS4_REGISTER_NID("vSMAm3cxYTY", "sceKernelMprotect", sceKernelMprotect);

PS4_API int32_t PS4_SYSV_ABI sceKernelMtypeprotect(const void* address, size_t length, int32_t memory_type,
                                                   int32_t protection) {
    return ps4::guest_call<&k::sceKernelMtypeprotect>("sceKernelMtypeprotect", address, length, memory_type,
                                                      protection);
}
PS4_REGISTER_NID("9bfdLIyuwCY", "sceKernelMtypeprotect", sceKernelMtypeprotect);

PS4_API int32_t PS4_SYSV_ABI sceKernelQueryMemoryProtection(void* address, void** start, void** end,
                                                            int32_t* protection) {
    return ps4::guest_call<&k::sceKernelQueryMemoryProtection>("sceKernelQueryMemoryProtection", address, start, end,
                                                               protection);
}
PS4_REGISTER_NID("WFcfL2lzido", "sceKernelQueryMemoryProtection", sceKernelQueryMemoryProtection);

}  // extern "C"
