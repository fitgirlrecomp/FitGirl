/* Test of xshader.dll (MinGW-w64 build of libs/shader) from freestanding PE code built like
 * d3d12_xs.dll (clang, x86_64-pc-windows-msvc, no CRT): the C ABI must work across the two
 * toolchains. Without arguments: ABI checks only. With pairs IN OUT (Windows paths without
 * spaces): translates each IN and writes the SPIR-V to OUT, so a script can compare it byte for
 * byte with the native build's output (differential test). */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) HANDLE CreateFileW(const unsigned short*, DWORD, DWORD, void*, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL ReadFile(HANDLE, void*, DWORD, DWORD*, void*);
__declspec(dllimport) BOOL GetFileSizeEx(HANDLE, long long*);
__declspec(dllimport) unsigned short* GetCommandLineW(void);
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
__declspec(dllimport) BOOL VirtualFree(void*, unsigned long long, DWORD);

typedef struct {
    unsigned status, format;
    const unsigned* words;
    unsigned long long word_count;
    const char* entry_point;
    const char* message;
} xsh_result;
typedef unsigned (*version_fn)(void);
typedef xsh_result* (*translate_fn)(const void*, unsigned long long);
typedef void (*free_fn)(xsh_result*);
typedef xsh_result* (*translate_with_fn)(const void*, unsigned long long, const void*);

static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

/* argv[1], argv[2] of a command line `exe in out` (no quoting). */
static int next_arg(unsigned short** p, unsigned short* out, int max) {
    unsigned short* s = *p;
    while (*s == ' ') ++s;
    int n = 0;
    while (*s && *s != ' ' && n < max - 1) out[n++] = *s++;
    out[n] = 0;
    *p = s;
    return n;
}

void start(void) {
    int pass = 1;
    static const unsigned short name[] = {'x', 's', 'h', 'a', 'd', 'e', 'r', '.', 'd', 'l', 'l', 0};
    void* dll = LoadLibraryW(name);
    pass &= ok("x1 xshader.dll loaded", dll != 0);
    if (!dll) finish(1, 0);
    version_fn version = (version_fn)GetProcAddress(dll, "xsh_abi_version");
    translate_fn translate = (translate_fn)GetProcAddress(dll, "xsh_translate");
    free_fn release = (free_fn)GetProcAddress(dll, "xsh_result_free");
    pass &= ok("x1 exports present", version && translate && release);
    if (!(version && translate && release)) finish(1, 0);
    pass &= ok("x2 ABI version 13 (compute workgroups, 3D textures)", version() == 13);
    translate_with_fn translate_with = (translate_with_fn)GetProcAddress(dll, "xsh_translate_with");
    pass &= ok("x2 xsh_translate_with exported", translate_with != 0);
    xsh_result* r = translate(0, 0);
    pass &= ok("x3 null blob: argument error with a message", r && r->status == 1 && r->message && r->message[0] && !r->words);
    if (r) release(r);
    static const unsigned char junk[8] = {'n', 'o', 't', 'D', 'X', 'B', 'C', 0};
    r = translate(junk, sizeof junk);
    pass &= ok("x4 junk: unsupported, format unknown", r && r->status == 2 && r->format == 0);
    if (r) release(r);
    r = translate_with ? translate_with(junk, sizeof junk, 0) : 0;
    pass &= ok("x4 translate_with(null options) behaves like translate", r && r->status == 2 && r->format == 0);
    if (r) release(r);

    /* ABI 3: RDNA2 machine code (v_bfrev_b32 v0, 60; exp mrt0 ... done compr vm; s_endpgm, the
     * shape of a title pixel shader writing a constant color) translated as a fragment stage. */
    typedef struct {
        unsigned size, stage, push_offset, user_sgprs, wave_size, bary_i, bary_j;
        int tgid_sgpr[3];
        unsigned local_size[3], local_id_vgprs, va_table_spec_id;
        unsigned param_copies; /* ABI 12 */
    } rdna_options; /* the ABI 12 layout on purpose: an ABI 13 DLL still accepts it (size 64) */
    typedef struct {
        xsh_result base;
        unsigned stage, params, position, smooth, flat, colors, depth, kills, push_words,
            texture_count;
        const void* textures;
        unsigned node_count;
        const void* nodes;
    } rdna_result;
    typedef rdna_result* (*rdna_fn)(const void*, unsigned long long, const rdna_options*);
    typedef void (*rdna_free_fn)(rdna_result*);
    rdna_fn rdna = (rdna_fn)GetProcAddress(dll, "xsh_translate_rdna");
    rdna_free_fn rdna_free = (rdna_free_fn)GetProcAddress(dll, "xsh_rdna_result_free");
    pass &= ok("x5 xsh_translate_rdna exported", rdna && rdna_free);
    if (rdna && rdna_free) {
        static const unsigned char code[] = {0xbc, 0x70, 0x00, 0x7e, 0x0f, 0x1c, 0x00, 0xf8,
                                             0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x81, 0xbf};
        rdna_options o = {sizeof(rdna_options), 3, 16, 13, 64, 0, 1, {-1, -1, -1}, {32, 1, 1}, 1, 100, 0};
        rdna_result* rr = rdna(code, sizeof code, &o);
        pass &= ok("x5 fragment stage translates: SPIR-V magic, MRT0 written, no textures",
                   rr && rr->base.status == 0 && rr->base.word_count > 5 &&
                       rr->base.words[0] == 0x07230203u && rr->colors == 1 && rr->texture_count == 0);
        if (rr) rdna_free(rr);
        o.stage = 9;
        rr = rdna(code, sizeof code, &o);
        pass &= ok("x5 bad stage: argument error with a message",
                   rr && rr->base.status == 1 && rr->base.message && rr->base.message[0]);
        if (rr) rdna_free(rr);
        rr = rdna(0, 0, &o);
        pass &= ok("x5 null code: argument error", rr && rr->base.status == 1);
        if (rr) rdna_free(rr);
        o.stage = 3;
        static const unsigned char junk_code[] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        rr = rdna(junk_code, sizeof junk_code, &o);
        pass &= ok("x5 undecodable code is refused, not translated",
                   rr && rr->base.status != 0 && rr->base.words == 0);
        if (rr) rdna_free(rr);
    }

    /* Differential mode: pairs IN OUT; one line per pair, failures counted. */
    unsigned short* cmd = GetCommandLineW();
    static unsigned short self[1024], in[1024], out[1024];
    next_arg(&cmd, self, 1024);
    int pairs = 0, translated = 0;
    while (next_arg(&cmd, in, 1024) && next_arg(&cmd, out, 1024)) {
        ++pairs;
        HANDLE f = CreateFileW(in, 0x80000000u /* GENERIC_READ */, 1, 0, 3 /* OPEN_EXISTING */, 0x80, 0);
        long long size = 0;
        if (f == (HANDLE)-1 || !GetFileSizeEx(f, &size) || size <= 0) {
            put("pair "); put_int(pairs); put(": input not readable\n");
            continue;
        }
        unsigned char* data = (unsigned char*)VirtualAlloc(0, (unsigned long long)size, 0x3000, 4);
        DWORD got = 0;
        BOOL read = data && ReadFile(f, data, (DWORD)size, &got, 0) && got == (DWORD)size;
        CloseHandle(f);
        r = read ? translate(data, (unsigned long long)size) : 0;
        VirtualFree(data, 0, 0x8000);
        if (r && r->status == 0 && r->word_count > 5 && r->words[0] == 0x07230203u) {
            HANDLE o = CreateFileW(out, 0x40000000u /* GENERIC_WRITE */, 0, 0, 2 /* CREATE_ALWAYS */, 0x80, 0);
            DWORD written = 0;
            if (o != (HANDLE)-1 && WriteFile(o, r->words, (DWORD)(r->word_count * 4), &written, 0) &&
                written == r->word_count * 4)
                ++translated;
            CloseHandle(o);
        } else {
            put("pair "); put_int(pairs); put(": status "); put_int(r ? (long)r->status : -1);
            put(" "); put(r ? r->message : "no result"); put("\n");
        }
        if (r) release(r);
    }
    if (pairs) {
        put("pairs "); put_int(pairs); put(" translated "); put_int(translated); put("\n");
    }
    finish(1, pass);
}
