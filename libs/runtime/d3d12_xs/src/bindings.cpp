// ABI 3 buffer descriptor tables. One SRV/UAV buffer per root table maps to set 0,
// binding RootParam::index. Each Dispatch owns a descriptor-set snapshot until retirement.
#include "objects.hpp"
#include "recording.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

namespace d3d {
namespace {
using namespace rt::com;
struct DescriptorSnapshot {
    Object header;
    uint32_t refs;
    VkDescriptorPool pool;
};
constinit void* snapshot_vtable[kSlots]{};
uint32_t add_ref(DescriptorSnapshot* s) {
    return __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
}
uint32_t release(DescriptorSnapshot* s) {
    const uint32_t refs = __atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs) {
        vkb::get().destroy_descriptor_pool(vkb::get().device, s->pool, nullptr);
        HeapFree(GetProcessHeap(), 0, s);
    }
    return refs;
}

bool buffer_info(CommandList* list, const RootParam& param, VkDescriptorBufferInfo* out) {
    HeapSlot slot{};
    const uint64_t handle = list->descriptor_tables[&param - list->compute_root->params];
    if (!heap_locate(handle, &slot) || !slot.increment ||
        param.table_offset > (UINT64_MAX - handle) / slot.increment)
        return false;
    CanonicalDescriptor view{};
    if (!heap_snapshot(list->descriptor_heaps[0],
                       handle + uint64_t{param.table_offset} * slot.increment, &view))
        return false;
    const bool srv = param.table_kind == 5;
    if (view.kind != (srv ? DescriptorKind::srv_buffer : DescriptorKind::uav_buffer))
        return false; // null/typed texture/counter semantics require additional Vulkan features
    ResourceDesc resource{};
    __builtin_memcpy(&resource, view.resource_desc, sizeof resource);
    const uint32_t at = srv ? 16 : 8;
    uint64_t first = 0, counter = 0;
    uint32_t count = 0, stride = 0, flags = 0, format = 0;
    __builtin_memcpy(&format, view.view_desc, 4);
    __builtin_memcpy(&first, view.view_desc + at, 8);
    __builtin_memcpy(&count, view.view_desc + at + 8, 4);
    __builtin_memcpy(&stride, view.view_desc + at + 12, 4);
    __builtin_memcpy(&flags, view.view_desc + 32, 4);
    if (!srv)
        __builtin_memcpy(&counter, view.view_desc + 24, 8);
    const bool raw = (flags & 1) != 0;
    if (resource.dimension != 1 || !count || counter || flags > 1 ||
        (raw ? (format != 39 || stride != 0) : (format != 0 || !stride)))
        return false;
    const uint64_t element = raw ? 4 : stride;
    if (first > resource.width / element || uint64_t{count} > resource.width / element - first)
        return false;
    const uint64_t offset = first * element, bytes = uint64_t{count} * element;
    if (view.address > UINT64_MAX - offset)
        return false;
    const auto& b = vkb::get();
    uint64_t buffer_offset = 0;
    if (!b.storage_buffer_bounds_alignment || bytes % b.storage_buffer_bounds_alignment ||
        bytes > b.max_storage_buffer_range ||
        !va_to_buffer(view.address + offset, bytes, &out->buffer, &buffer_offset,
                      list->ownership) ||
        buffer_offset % b.storage_buffer_alignment)
        return false;
    out->offset = buffer_offset;
    out->range = bytes;
    return true;
}
} // namespace

bool bind_compute_tables(CommandList* list) {
    const RootLayout& root = *list->compute_root;
    if (!root.table_count)
        return true;
    VkDescriptorBufferInfo infos[kMaxRootParams]{};
    for (uint32_t i = 0; i < root.param_count; ++i) {
        const RootParam& param = root.params[i];
        if (param.type == 0 && !buffer_info(list, param, &infos[param.index])) {
            rt::Line()
                .str("d3d12_xs.dll: Dispatch refused: unsupported or invalid buffer table")
                .kv("root", i)
                .emit();
            return false;
        }
    }
    const auto& b = vkb::get();
    auto* snapshot = static_cast<DescriptorSnapshot*>(
        HeapAlloc(GetProcessHeap(), 0, sizeof(DescriptorSnapshot)));
    if (!snapshot) {
        list->ownership->valid = false;
        return false;
    }
    static constinit uint32_t once = 0;
    init_vtable_once(snapshot_vtable, &once, [](void** vt) {
        vt[1] = reinterpret_cast<void*>(&add_ref);
        vt[2] = reinterpret_cast<void*>(&release);
    });
    *snapshot = {{snapshot_vtable, "d3d12_xs.dll", "descriptor-snapshot", &rt::kIUnknown},
                 1,
                 VK_NULL_HANDLE};
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, root.table_count};
    VkDescriptorPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool.maxSets = 1;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    if (b.create_descriptor_pool(b.device, &pool, nullptr, &snapshot->pool) != VK_SUCCESS) {
        HeapFree(GetProcessHeap(), 0, snapshot);
        list->ownership->valid = false;
        return false;
    }
    VkDescriptorSetAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate.descriptorPool = snapshot->pool;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &root.table_layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (b.allocate_descriptor_sets(b.device, &allocate, &set) != VK_SUCCESS ||
        !recording_hold(list->ownership, snapshot)) {
        release(snapshot);
        list->ownership->valid = false;
        return false;
    }
    VkWriteDescriptorSet writes[kMaxRootParams]{};
    for (uint32_t i = 0; i < root.table_count; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &infos[i];
    }
    b.update_descriptor_sets(b.device, root.table_count, writes, 0, nullptr);
    b.cmd_bind_descriptor_sets(list->cb, VK_PIPELINE_BIND_POINT_COMPUTE, root.layout, 0, 1, &set, 0,
                               nullptr);
    release(snapshot);
    return true;
}
} // namespace d3d
