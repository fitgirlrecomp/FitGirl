// ID3D12Device::CreateCommandSignature (device slot 41, public order; the title's riid at
// exe+0x1461e0678 is IID_ID3D12CommandSignature) and ID3D12CommandSignature.
//
// D3D12_COMMAND_SIGNATURE_DESC {ByteStride, NumArgumentDescs, pArgumentDescs, NodeMask}; each
// D3D12_INDIRECT_ARGUMENT_DESC is 16 bytes: Type, then up to three uint32 (slot, or root
// parameter index, destination offset and count for constants). Types: 0 DRAW, 1 DRAW_INDEXED,
// 2 DISPATCH, 3 VERTEX_BUFFER_VIEW, 4 INDEX_BUFFER_VIEW, 5 CONSTANT, 6 CBV, 7 SRV, 8 UAV,
// 9 DISPATCH_RAYS, 10 DISPATCH_MESH, 11 INCREMENTING_CONSTANT.
// Console types: the title also creates a signature with type 0x69 and stride 12 next to DISPATCH
// (2, stride 12) and DISPATCH_MESH (10, stride 12) (exe+0x1424794da); the console accepts it
// and the title treats a failure as fatal. Types above 11 are therefore accepted and logged; their
// meaning (a console dispatch variant, by the 12-byte stride) is unknown.
// The object keeps a copy of the desc for ExecuteIndirect, which is not implemented yet.
#include <rt/com.hpp>
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

constexpr rt::Guid kCommandSignatureIid = rt::guid("c36a797c-ec80-4f0a-8985-a7b2475082d1");

struct SignatureDesc {
    uint32_t byte_stride;
    uint32_t num_arguments;
    const uint32_t* arguments; // 4 uint32 each
    uint32_t node_mask;
};
static_assert(sizeof(SignatureDesc) == 24);

constinit void* g_vt_signature[kSlots] = {};

struct CommandSignature {
    Object header;
    uint32_t refs;
    uint32_t byte_stride, num_arguments;
    const void* root_signature; // not referenced (only used to validate on the console)
    uint32_t* arguments;        // copy, after the struct
};

uint32_t signature_add_ref(CommandSignature* s) {
    return __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
}
uint32_t signature_release(CommandSignature* s) {
    const uint32_t left = __atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0)
        HeapFree(GetProcessHeap(), 0, s);
    return left;
}
HRESULT signature_get_device(CommandSignature*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

} // namespace

HRESULT create_command_signature(const void* desc_in, const void* root_signature,
                                 const void* riid, void** out, void* caller) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kCommandSignatureIid)) {
        Line().str("d3d12_xs.dll: CreateCommandSignature riid=").guid(riid).str(" unknown").emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateCommandSignature(unknown riid)", caller,
                 reinterpret_cast<uint64_t>(desc_in), reinterpret_cast<uint64_t>(root_signature),
                 0, 0);
    }
    if (desc_in == nullptr)
        return kInvalidArg;
    const auto& d = *static_cast<const SignatureDesc*>(desc_in);
    const bool valid = d.num_arguments != 0 && d.num_arguments <= 64 && d.arguments != nullptr;
    bool console_type = false;
    for (uint32_t i = 0; valid && i < d.num_arguments; ++i)
        console_type = console_type || d.arguments[4 * i] > 11;
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 32) || !valid || console_type) {
        Line l;
        l.str("d3d12_xs.dll: CreateCommandSignature")
            .kv("stride", d.byte_stride)
            .kv("arguments", d.num_arguments)
            .kv("root_signature", reinterpret_cast<uint64_t>(root_signature))
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .str(" args=");
        for (uint32_t i = 0; d.arguments != nullptr && i < d.num_arguments && i < 64; ++i)
            l.str(i == 0 ? "" : ",")
                .dec(d.arguments[4 * i])
                .str(":")
                .dec(d.arguments[4 * i + 1])
                .str("/")
                .dec(d.arguments[4 * i + 2])
                .str("/")
                .dec(d.arguments[4 * i + 3]);
        if (!valid)
            l.str(" -> E_INVALIDARG");
        else if (console_type)
            l.str(" (console argument type, meaning unknown)");
        l.emit();
    }
    if (!valid)
        return kInvalidArg;
    const uint64_t arg_bytes = 16ull * d.num_arguments;
    auto* s = static_cast<CommandSignature*>(
        HeapAlloc(GetProcessHeap(), 0, sizeof(CommandSignature) + arg_bytes));
    if (s == nullptr)
        return kOutOfMemory;
    static constinit uint32_t once = 0;
    init_vtable_once(g_vt_signature, &once, [](void**) {
        g_vt_signature[1] = reinterpret_cast<void*>(&signature_add_ref);
        g_vt_signature[2] = reinterpret_cast<void*>(&signature_release);
        g_vt_signature[6] = reinterpret_cast<void*>(&object_set_name);
        g_vt_signature[7] = reinterpret_cast<void*>(&signature_get_device);
    });
    *s = CommandSignature{
        {g_vt_signature, "d3d12_xs.dll", "ID3D12CommandSignature", &kCommandSignatureIid},
        1,
        d.byte_stride,
        d.num_arguments,
        root_signature,
        reinterpret_cast<uint32_t*>(s + 1)};
    __builtin_memcpy(s->arguments, d.arguments, arg_bytes);
    *out = s;
    return kOk;
}

bool command_signature_info(const void* signature, uint32_t* byte_stride, uint32_t* num_arguments,
                            uint32_t* first_type) {
    const auto* s = static_cast<const CommandSignature*>(signature);
    if (s == nullptr || s->header.vtable != g_vt_signature)
        return false;
    *byte_stride = s->byte_stride;
    *num_arguments = s->num_arguments;
    *first_type = s->num_arguments != 0 ? s->arguments[0] : ~0u;
    return true;
}

} // namespace d3d
