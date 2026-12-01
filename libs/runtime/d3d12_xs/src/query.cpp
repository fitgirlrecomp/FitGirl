// ID3D12Device::CreateQueryHeap (device slot 39, public order; the title's riid at
// exe+0x1461e06f8 is IID_ID3D12QueryHeap) and ID3D12QueryHeap over a VkQueryPool.
//
// D3D12_QUERY_HEAP_DESC {Type, Count, NodeMask}. Types mapped:
//   0 OCCLUSION                -> VK_QUERY_TYPE_OCCLUSION
//   1 TIMESTAMP, 5 COPY_QUEUE_TIMESTAMP -> VK_QUERY_TYPE_TIMESTAMP
//   2 PIPELINE_STATISTICS     -> VK_QUERY_TYPE_PIPELINE_STATISTICS with all 11 counters; the
//     D3D12_QUERY_DATA_PIPELINE_STATISTICS fields and VkQueryPipelineStatisticFlagBits come in
//     the same order (IA vertices, IA primitives, VS, GS invocations, GS primitives, clipper
//     invocations and primitives, PS, HS, DS, CS invocations). Needs pipelineStatisticsQuery.
// Other types (stream-output statistics, video) stop with a diagnostic.
// The heap is only created here; recording queries (BeginQuery, EndQuery, ResolveQueryData on
// the command list) is not implemented yet.
#include <rt/com.hpp>
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

constexpr rt::Guid kQueryHeapIid = rt::guid("0d9658ae-ed45-469e-a61d-970ec583cab4");

constinit void* g_vt_query_heap[kSlots] = {};

struct QueryHeap {
    Object header;
    uint32_t refs;
    uint32_t type, count;
    VkQueryPool pool;
};

uint32_t query_heap_add_ref(QueryHeap* q) {
    return __atomic_add_fetch(&q->refs, 1, __ATOMIC_RELAXED);
}
uint32_t query_heap_release(QueryHeap* q) {
    const uint32_t left = __atomic_sub_fetch(&q->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        const auto& b = vkb::get();
        b.destroy_query_pool(b.device, q->pool, nullptr);
        HeapFree(GetProcessHeap(), 0, q);
    }
    return left;
}
HRESULT query_heap_get_device(QueryHeap*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

} // namespace

bool query_heap_info(const void* heap, uint32_t* type, uint32_t* count) {
    const auto* q = static_cast<const QueryHeap*>(heap);
    if (q == nullptr || q->header.vtable != g_vt_query_heap)
        return false;
    *type = q->type;
    *count = q->count;
    return true;
}

HRESULT create_query_heap(const uint32_t* desc, const void* riid, void** out, void* caller) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kQueryHeapIid)) {
        Line().str("d3d12_xs.dll: CreateQueryHeap riid=").guid(riid).str(" unknown").emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateQueryHeap(unknown riid)", caller,
                 reinterpret_cast<uint64_t>(desc), 0, 0, 0);
    }
    if (desc == nullptr || desc[1] == 0)
        return kInvalidArg;
    const uint32_t type = desc[0], count = desc[1];
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 32))
        Line()
            .str("d3d12_xs.dll: CreateQueryHeap")
            .kv("type", type)
            .kv("count", count)
            .kv("node_mask", desc[2])
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
    VkQueryType vk_type;
    if (type == 0)
        vk_type = VK_QUERY_TYPE_OCCLUSION;
    else if (type == 1 || type == 5)
        vk_type = VK_QUERY_TYPE_TIMESTAMP;
    else if (type == 2 && vkb::get().pipeline_statistics)
        vk_type = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    else
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateQueryHeap(query type)", caller, type, count,
                 0, 0);
    const auto& b = vkb::get();
    VkQueryPoolCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    ci.queryType = vk_type;
    ci.queryCount = count;
    if (vk_type == VK_QUERY_TYPE_PIPELINE_STATISTICS)
        ci.pipelineStatistics = 0x7ff; // all 11 counters, D3D12 order
    VkQueryPool pool = VK_NULL_HANDLE;
    const VkResult vr = b.create_query_pool(b.device, &ci, nullptr, &pool);
    if (vr != VK_SUCCESS) {
        Line().str("d3d12_xs.dll: vkCreateQueryPool failed").kv("VkResult", static_cast<uint32_t>(vr))
            .emit();
        return kOutOfMemory;
    }
    auto* q = static_cast<QueryHeap*>(HeapAlloc(GetProcessHeap(), 0, sizeof(QueryHeap)));
    if (q == nullptr) {
        b.destroy_query_pool(b.device, pool, nullptr);
        return kOutOfMemory;
    }
    static constinit uint32_t once = 0;
    init_vtable_once(g_vt_query_heap, &once, [](void**) {
        g_vt_query_heap[1] = reinterpret_cast<void*>(&query_heap_add_ref);
        g_vt_query_heap[2] = reinterpret_cast<void*>(&query_heap_release);
        g_vt_query_heap[6] = reinterpret_cast<void*>(&object_set_name);
        g_vt_query_heap[7] = reinterpret_cast<void*>(&query_heap_get_device);
    });
    *q = QueryHeap{{g_vt_query_heap, "d3d12_xs.dll", "ID3D12QueryHeap", &kQueryHeapIid},
                   1,
                   type,
                   count,
                   pool};
    *out = q;
    return kOk;
}

} // namespace d3d
