// Block codec hook for XCRDAPI requests with a BCPack mode (options bits 1..4; the title's pack
// chunks with codec values 1..7, which equal the texture's BC format; Helios RAI-16 identified
// them as BCPack). No decoder is linked yet: the decoder library (libs/codec/bcpack, Helios) waits
// for the licensing / provenance decision on RAI-16, so every mode is refused with
// ERROR_NOT_SUPPORTED as before, now with the mode named (first request per mode logged).
//
// XCRDAPI_TEST_BLOCK_CODEC=identity (tests only, never set in boots): an identity "codec" (output
// = input, sizes must match) so fixtures can exercise staging, the zlib intermediate and delivery
// without a real decoder.
#include <rt/diag.hpp>

#include "storage.hpp"

extern "C" __declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);

namespace ds {

namespace {
bool test_identity() {
    static constinit int state = 0; // 0 unknown, 1 off, 2 on
    if (state == 0) {
        char v[16] = {};
        const rt::DWORD n = GetEnvironmentVariableA("XCRDAPI_TEST_BLOCK_CODEC", v, sizeof v);
        const char* want = "identity"; // no CRT: compared by hand
        bool same = n == 8;
        for (int i = 0; same && i < 8; ++i)
            same = v[i] == want[i];
        state = same ? 2 : 1;
        if (state == 2)
            rt::Line().str("XCRDAPI.dll: XCRDAPI_TEST_BLOCK_CODEC=identity (tests only)").emit();
    }
    return state == 2;
}
} // namespace

// Checked before any I/O, so an unsupported mode is refused as before (ERROR_NOT_SUPPORTED, no
// read; regression fixture wine_xcrdapi_queue "unsupported BCPack reported").
bool block_decode_supported(unsigned mode, size_t src_size, size_t dst_size) {
    if (test_identity())
        return true;
    static constinit uint32_t logged = 0; // one bit per mode
    if (mode < 16 && !(__atomic_fetch_or(&logged, 1u << mode, __ATOMIC_RELAXED) & (1u << mode)))
        rt::Line().str("XCRDAPI.dll: block codec (BCPack) mode not decoded: no decoder linked (RAI-16)")
            .kv("mode", mode).kv("source_size", src_size).kv("destination_size", dst_size).emit();
    return false;
}

HRESULT block_decode(unsigned mode, const void* src, size_t src_size, void* dst, size_t dst_size) {
    if (!block_decode_supported(mode, src_size, dst_size))
        return kUnsupported;
    if (src_size != dst_size) // the identity codec
        return kInvalidArg;
    __builtin_memcpy(dst, src, dst_size);
    return kOk;
}

} // namespace ds
