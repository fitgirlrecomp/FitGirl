/* Optional lifetime contract for borrowed buffer imports, version 1.
 * Attach an IUnknown identity that owns the entire reported import interval. Its final
 * Release may unmap/free that memory. The runtime retains it until the backing import,
 * every alias and every GPU recording retire. Duplicate identities are retained once.
 * The caller keeps resource and owner alive during Attach. Owner must not retain a resource
 * in this allocation (ownership cycle), or directly free/remap the interval while leased.
 * Existing unleased borrowed imports retain the caller-managed accessibility contract.
 * This cannot protect against unrelated VirtualFree/VirtualProtect/remapping calls. */
#ifndef XRUNTIME_MEMORY_H
#define XRUNTIME_MEMORY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct XrmAllocationInfo {
    uint32_t size, flags; /* 1 runtime-owned, 2 borrowed owner attached, 4 raw VA table mapped */
    uint64_t base, bytes, device_address;
} XrmAllocationInfo;
int32_t XRuntimeGetBufferAllocation(void* resource, XrmAllocationInfo* info);
int32_t XRuntimeAttachAllocationOwner(void* resource, void* owner_unknown);
#ifdef __cplusplus
}
#endif
#endif
