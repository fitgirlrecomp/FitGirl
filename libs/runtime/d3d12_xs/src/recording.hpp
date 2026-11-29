// Immutable ownership snapshot per command-buffer recording. A list can reset while an
// earlier snapshot is submitted. The submission worker releases its snapshot on GPU completion.
#pragma once
#include "objects.hpp"

namespace d3d {
struct RetainedObject;
struct LateBinding; // textured draws re-checked at submission (rdna_draw.cpp)
struct Recording {
    uint32_t refs;
    CommandAllocator* allocator;
    uint64_t generation;
    uint32_t pending;
    bool valid;
    bool indirect_addresses;
    RetainedObject* objects;
    // Current descriptor-arena chunk of this recording (also in `objects`, which owns it).
    void* arena_chunk;
    uint32_t arena_used;
    LateBinding* late; // singly linked, HeapAlloc'd, freed with the recording
};
bool allocator_busy(CommandAllocator* allocator);
void late_bindings_free(LateBinding* head); // rdna_draw.cpp
Recording* recording_create(CommandAllocator* allocator);
void recording_retain(Recording* recording);
void recording_release(Recording* recording);
bool recording_hold(Recording* recording, const void* object);
// Submits one batch and owns recordings/fence until the internal timeline reaches its serial.
VkResult submit_recordings(const VkSubmitInfo2& info, Recording* const* recordings, uint32_t count,
                           void* fence = nullptr, uint64_t* serial = nullptr);
void wait_for_retirement(uint64_t serial);
} // namespace d3d
