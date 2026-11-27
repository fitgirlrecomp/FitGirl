/* Placeholder and address-requirement contract of the host (own code, no CRT).
 *
 * Checks the Win32 behaviour that an xmem.dll replacement needs: 64 KiB reservations that
 * take physical pages later, the same page shown at two addresses, pages returned to
 * placeholders and joined again, and reservations kept inside an address window.
 *
 * Built twice (cmake/RuntimeFixtures.cmake):
 *   placeholder_test.exe          expected: exit 0, stdout = expected-placeholder-pass.txt
 *   placeholder_control.exe       -DXMEM_CONTROL_NO_PLACEHOLDER: the first reservation is a
 *                                 plain one, so every replacement must be refused: exit 1.
 * Exit codes: 0 PASS, 1 a check failed, 2 an API could not be resolved.
 */
#include "../tls/common.h"

typedef unsigned long long u64;
typedef unsigned int u32;

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) int VirtualFree(void*, u64, DWORD);
__declspec(dllimport) u64 VirtualQuery(const void*, void*, u64);
__declspec(dllimport) HANDLE CreateFileMappingW(HANDLE, void*, DWORD, DWORD, DWORD,
                                                const unsigned short*);

#define PAGE (64ull << 10)
#define MIB (1ull << 20)
#define GIB (1ull << 30)
#define MEM_COMMIT 0x1000u
#define MEM_RESERVE 0x2000u
#define MEM_REPLACE_PLACEHOLDER 0x4000u
#define MEM_RELEASE 0x8000u
#define MEM_RESERVE_PLACEHOLDER 0x40000u
#define MEM_PRESERVE_PLACEHOLDER 0x2u
#define MEM_COALESCE_PLACEHOLDERS 0x1u
#define MEM_MAPPED 0x40000u
#define PAGE_NOACCESS 0x1u
#define PAGE_READWRITE 0x4u
#define SEC_COMMIT 0x8000000u
#define SELF ((HANDLE)(long long)-1)

typedef struct {
    void* lowest;
    void* highest;
    u64 alignment;
} address_requirements;
typedef struct {
    u64 type; /* low 8 bits: MemExtendedParameterAddressRequirements = 1 */
    void* pointer;
} extended_parameter;
typedef struct {
    void* base;
    void* allocation_base;
    DWORD allocation_protect;
    unsigned short partition;
    u64 region_size;
    DWORD state, protect, type;
} basic_information;

typedef void* (*virtual_alloc2_fn)(HANDLE, void*, u64, u32, u32, extended_parameter*, u32);
typedef void* (*map_view3_fn)(HANDLE, HANDLE, void*, u64, u64, u32, u32, extended_parameter*,
                              u32);
typedef int (*unmap_view2_fn)(HANDLE, void*, u32);

static virtual_alloc2_fn virtual_alloc2;
static map_view3_fn map_view3;
static unmap_view2_fn unmap_view2;

static basic_information query(const void* at) {
    basic_information info;
    memset(&info, 0, sizeof info);
    VirtualQuery(at, &info, sizeof info);
    return info;
}
static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

static void* reserve_in(u64 size, u32 kind, u32 protect, u64 lowest, u64 highest, u64 align) {
    address_requirements req = {(void*)lowest, (void*)highest, align};
    extended_parameter param = {1, &req};
    return virtual_alloc2(0, 0, size, kind, protect, &param, 1);
}
static void* map(HANDLE section, char* at, u64 offset, u64 len) {
    return map_view3(section, SELF, at, offset, len, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, 0,
                     0);
}
/* Carve [at, at + len) out of the placeholder holding it. */
static int split(char* at, u64 len) {
    return VirtualFree(at, len, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
}

static int placeholders(void) {
    int pass = 1;
#ifdef XMEM_CONTROL_NO_PLACEHOLDER
    const u32 kind = MEM_RESERVE;
#else
    const u32 kind = MEM_RESERVE | MEM_RESERVE_PLACEHOLDER;
#endif
    char* base = virtual_alloc2(0, 0, 4 * PAGE, kind, PAGE_NOACCESS, 0, 0);
    pass &= ok("p1 placeholder of 4 pages reserved", base != 0);
    if (!base) return 0;
    pass &= ok("p1 state is reserved", query(base).state == MEM_RESERVE);

    HANDLE section = CreateFileMappingW(SELF, 0, PAGE_READWRITE | SEC_COMMIT, 0, 2 * PAGE, 0);
    pass &= ok("p2 section of 2 pages created", section != 0);
    if (!section) return 0;

    pass &= ok("p3 page 0 split from the placeholder", split(base, PAGE));
    char* view0 = map(section, base, 0, PAGE);
    pass &= ok("p3 section page 0 replaces placeholder page 0", view0 == base);
    if (view0 != base) {
        VirtualFree(base, 0, MEM_RELEASE);
        CloseHandle(section);
        return 0;
    }
    basic_information info = query(base);
    pass &= ok("p3 view is committed and mapped", info.state == MEM_COMMIT && info.type == MEM_MAPPED);
    pass &= ok("p3 neighbour page stays reserved", query(base + PAGE).state == MEM_RESERVE);

    volatile u32* first = (volatile u32*)base;
    volatile u32* alias = (volatile u32*)(base + PAGE);
    *first = 0x11111111u;
    pass &= ok("p4 page 1 split from the placeholder", split(base + PAGE, PAGE));
    pass &= ok("p4 section page 0 also shown at page 1", map(section, base + PAGE, 0, PAGE) == base + PAGE);
    pass &= ok("p4 alias reads what page 0 wrote", *alias == 0x11111111u);
    *alias = 0x22222222u;
    pass &= ok("p4 page 0 reads what the alias wrote", *first == 0x22222222u);

    pass &= ok("p5 page 0 unmapped back to a placeholder", unmap_view2(SELF, base, MEM_PRESERVE_PLACEHOLDER));
    pass &= ok("p5 page 0 is reserved again", query(base).state == MEM_RESERVE);
    pass &= ok("p5 alias keeps the contents", *alias == 0x22222222u);

    pass &= ok("p6 section page 1 maps over page 0", map(section, base, PAGE, PAGE) == base);
    pass &= ok("p6 fresh section page reads zero", *first == 0u);

    pass &= ok("p7 page 0 unmapped", unmap_view2(SELF, base, MEM_PRESERVE_PLACEHOLDER));
    pass &= ok("p7 page 1 unmapped", unmap_view2(SELF, base + PAGE, MEM_PRESERVE_PLACEHOLDER));
    pass &= ok("p7 pages 0-1 coalesced",
               VirtualFree(base, 2 * PAGE, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS));
    pass &= ok("p7 one view of 2 pages fills the joined placeholder",
               map(section, base, 0, 2 * PAGE) == base);
    pass &= ok("p7 page 0 of the 2-page view shows section page 0", *first == 0x22222222u);
    pass &= ok("p7 2-page view unmapped", unmap_view2(SELF, base, MEM_PRESERVE_PLACEHOLDER));

    pass &= ok("p8 placeholder 0-1 released", VirtualFree(base, 0, MEM_RELEASE));
    pass &= ok("p8 placeholder 2-3 released", VirtualFree(base + 2 * PAGE, 0, MEM_RELEASE));
    pass &= ok("p8 section closed", CloseHandle(section));
    return pass;
}

static int plain_reservation_refuses_replacement(void) {
    char* plain = virtual_alloc2(0, 0, PAGE, MEM_RESERVE, PAGE_NOACCESS, 0, 0);
    HANDLE section = CreateFileMappingW(SELF, 0, PAGE_READWRITE | SEC_COMMIT, 0, PAGE, 0);
    int pass = ok("n1 plain reservation and section", plain != 0 && section != 0);
    if (plain && section) pass &= ok("n1 replacement of a plain reservation refused", map(section, plain, 0, PAGE) == 0);
    if (plain) VirtualFree(plain, 0, MEM_RELEASE);
    if (section) CloseHandle(section);
    return pass;
}

static int address_windows(void) {
    int pass = 1;
    const u64 low = 4 * GIB, high = (1ull << 40) - 1;

    /* The size and kind the title's first XMemVirtualAlloc asks for (boot-...-args1). */
    const u64 big = 24 * GIB;
    char* gpu = reserve_in(big, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, low, high, 0);
    pass &= ok("a1 24 GiB placeholder inside [4 GiB, 2^40)", gpu != 0 && (u64)gpu >= low && (u64)gpu + big - 1 <= high);
    if (gpu) pass &= ok("a1 released", VirtualFree(gpu, 0, MEM_RELEASE));

    int aligned = 1, got = 1;
    for (int i = 0; i < 8; i++) {
        char* p = reserve_in(8 * MIB, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, low, high, 2 * MIB);
        got &= p != 0;
        aligned &= p != 0 && ((u64)p & (2 * MIB - 1)) == 0 && (u64)p >= low && (u64)p + 8 * MIB - 1 <= high;
        if (p) VirtualFree(p, 0, MEM_RELEASE);
    }
    pass &= ok("a2 8 commits of 8 MiB granted", got);
    pass &= ok("a2 all 2 MiB aligned inside the window", aligned);

    const u64 small = 256 * MIB;
    char* low32 = reserve_in(small, MEM_RESERVE, PAGE_NOACCESS, 0, 0xffffffffull, 0);
    pass &= ok("a3 256 MiB reservation below 4 GiB", low32 != 0 && (u64)low32 + small - 1 <= 0xffffffffull);
    if (low32) VirtualFree(low32, 0, MEM_RELEASE);
    return pass;
}

void start(void) {
    static const unsigned short name[] = {'k', 'e', 'r', 'n', 'e', 'l', 'b', 'a', 's', 'e', '.', 'd', 'l', 'l', 0};
    void* kb = LoadLibraryW(name);
    if (kb) {
        virtual_alloc2 = (virtual_alloc2_fn)GetProcAddress(kb, "VirtualAlloc2");
        map_view3 = (map_view3_fn)GetProcAddress(kb, "MapViewOfFile3");
        unmap_view2 = (unmap_view2_fn)GetProcAddress(kb, "UnmapViewOfFile2");
    }
    const int api_ok = virtual_alloc2 && map_view3 && unmap_view2;
    put(api_ok ? "kernelbase VirtualAlloc2 MapViewOfFile3 UnmapViewOfFile2 resolved\n"
               : "kernelbase placeholder API missing\n");
    if (!api_ok) finish(0, 0);
    int pass = placeholders();
    pass &= plain_reservation_refuses_replacement();
    pass &= address_windows();
    finish(1, pass);
}
