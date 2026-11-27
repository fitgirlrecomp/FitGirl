// D3D12 objects of d3d12_xs.dll other than the device (one .cpp per object kind).
#pragma once

#include <stdint.h>

#include <rt/com.hpp>

#include "vk_backend.hpp"

namespace d3d {

using rt::com::HRESULT;
using rt::com::Object;

// The device object, for GetDevice on child objects.
Object* device();

// ID3D12CommandAllocator over a VkCommandPool (allocator.cpp). The layout is shared because the
// command lists (next) allocate their command buffers from it.
struct CommandAllocator {
    Object header;
    uint32_t type; // D3D12_COMMAND_LIST_TYPE
    VkCommandPool pool;
    uint32_t refs;
};
void allocator_setup();
HRESULT create_command_allocator(uint32_t type, const void* riid, void** out);

// Console graphics command list (commandlist.cpp). The title's inlined code reads the list
// object directly: a put pointer at +0x18, limits from +0x20 (it compares put with +0x28 before
// writing a packet in place), flags around +0x140, and more state (verified at exe+0x56b13 and
// exe+0xbfe47; the region is said to run to about +0x960). That region stays zero, so every
// inline check fails and each command reaches the vtable as a call. Our own fields come after
// it.
inline constexpr unsigned kListConsoleArea = 0x1000;
struct CommandList {
    void** vtable;
    uint8_t console[kListConsoleArea - sizeof(void*)];
    // ours
    Object meta; // for the log (its vtable field is unused)
    CommandAllocator* allocator;
    VkCommandBuffer cb;
    uint32_t type;
    uint32_t refs;
    bool recording;
};
void list_setup();
HRESULT create_command_list(const void* desc, CommandAllocator* allocator, void* pso,
                            const void* riid, void** out);

// D3D12_RESOURCE_DESC (public d3d12.h), 56 bytes.
struct ResourceDesc {
    uint32_t dimension; // 1 BUFFER, 2/3/4 TEXTURE1D/2D/3D
    uint64_t alignment;
    uint64_t width;
    uint32_t height;
    uint16_t depth_or_array_size;
    uint16_t mip_levels;
    uint32_t format; // DXGI_FORMAT
    uint32_t sample_count;
    uint32_t sample_quality;
    uint32_t layout;
    uint32_t flags;
};
static_assert(sizeof(ResourceDesc) == 56);

// Resources placed at a title address (resource.cpp).
void resource_setup();
HRESULT create_placed_resource_at(uint64_t address, const ResourceDesc* desc,
                                  uint32_t initial_state, const void* clear_value, const void* riid,
                                  void** out);

// ID3D12DescriptorHeap (descriptor_heap.cpp). `increment` is the device's increment for the
// heap type.
void heap_setup();
HRESULT create_descriptor_heap(const void* desc, uint32_t increment, const void* riid, void** out);

// ID3D12Fence over a Vulkan timeline semaphore (fence.cpp).
void fence_setup();
HRESULT create_fence(uint64_t initial_value, uint32_t flags, const void* riid, void** out);

} // namespace d3d
