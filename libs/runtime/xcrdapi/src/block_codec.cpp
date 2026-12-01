// Block codec hook for XCRDAPI requests with a BCPack mode (options bits 1..4; the title's pack
// chunks with codec values 1..7, which equal the texture's BC format; Helios RAI-16 identified
// them as BCPack). No decoder is linked yet: the decoder library (libs/codec/bcpack, Helios) waits
// for the licensing / provenance decision on RAI-16, so every mode is refused with
// ERROR_NOT_SUPPORTED as before, now with the mode named (first request per mode logged).
//
// XCRDAPI_TEST_BLOCK_CODEC=identity (tests only, never set in boots): an identity "codec" (output
// = input, sizes must match) so fixtures can exercise staging, the zlib intermediate and delivery
// without a real decoder.
// XCRDAPI_TEST_BLOCK_CODEC=zero (diagnostic boots only, never a fix): every mode "decodes" to zero
// blocks and succeeds, to tell whether the title waits on the refused requests' status (the
// LEGAL NOTICES screen without CONTINUE, boots t5/t6) or only lacks their texels.
#include <rt/diag.hpp>

#include "storage.hpp"

extern "C" __declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);

namespace ds {

namespace {
enum class TestCodec { unknown, off, identity, zero };
bool is(const char* v, rt::DWORD n, const char* want) { // no CRT: compared by hand
    rt::DWORD k = 0;
    while (want[k] != 0)
        ++k;
    bool same = n == k;
    for (rt::DWORD i = 0; same && i < k; ++i)
        same = v[i] == want[i];
    return same;
}
TestCodec test_codec() {
    static constinit TestCodec state = TestCodec::unknown;
    if (state == TestCodec::unknown) {
        char v[16] = {};
        const rt::DWORD n = GetEnvironmentVariableA("XCRDAPI_TEST_BLOCK_CODEC", v, sizeof v);
        state = is(v, n, "identity") ? TestCodec::identity : is(v, n, "zero") ? TestCodec::zero : TestCodec::off;
        if (state != TestCodec::off)
            rt::Line().str("XCRDAPI.dll: XCRDAPI_TEST_BLOCK_CODEC=").str(v).str(" (tests / diagnostics only)").emit();
    }
    return state;
}
} // namespace

// Checked before any I/O, so an unsupported mode is refused as before (ERROR_NOT_SUPPORTED, no
// read; regression fixture wine_xcrdapi_queue "unsupported BCPack reported").
bool block_decode_supported(unsigned mode, size_t src_size, size_t dst_size) {
    if (test_codec() != TestCodec::off)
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
    if (test_codec() == TestCodec::zero) {
        __builtin_memset(dst, 0, dst_size);
        return kOk;
    }
    if (src_size != dst_size) // the identity codec
        return kInvalidArg;
    __builtin_memcpy(dst, src, dst_size);
    return kOk;
}

} // namespace ds
