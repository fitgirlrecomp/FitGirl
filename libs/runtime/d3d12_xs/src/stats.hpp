// Counters for synchronization and submission (ADR-0003): how often the layer records
// barriers, creates and closes lists, and waits on fences. Printed once at process detach
// (also when a diagnostic stub ends the process), so every boot reports them.
#pragma once

#include <stdint.h>

namespace d3d::stats {

enum Counter : unsigned {
    kListsCreated,
    kListsClosed,
    kConsoleSyncs,    // slots 131/132
    kFullBarriers,    // vkCmdPipelineBarrier ALL -> ALL recorded
    kFenceSignalsCpu, // ID3D12Fence::Signal
    kFenceWaitsBlocking,
    kFenceWaitThreads,     // SetEventOnCompletion that needed a waiter thread
    kQueueSubmits,         // vkQueueSubmit calls (none yet)
    kViewsNull,            // views created with a null resource (null descriptors)
    kViewsAtAddress,       // console slot 70 views (canonical only, no guest encoding)
    kViewsBuffer,          // SRV/UAV of a buffer resource (canonical only, no guest encoding)
    kViewsTexture,         // SRV/UAV of a texture resource (canonical only, no guest encoding)
    kSamplers,             // console slot 61 samplers (canonical raw desc only)
    kDispatches,           // vkCmdDispatch recorded
    kComputePipelines,     // compute VkPipelines built
    kIsaPipelines,         // slot 67 pipelines (RDNA2 code, not runnable)
    kIsaGraphicsPipelines, // slot 57 pipelines (RDNA2 code, not runnable)
    kDescriptorCopies,     // CopyDescriptorsSimple descriptors copied
    kShadersTranslated,    // pipeline shaders translated by xshader.dll
    kShadersFailed,        // ... that it rejected
    kShaderTranslateUs,    // total translation time, microseconds
    kUnresolvedListOps,    // console list calls recorded but not implemented (slot 74)
    kTextureLayoutTransitions, // enhanced-barrier texture entries seen (layouts not applied: no VkImage yet)
    kRdnaPsOk, kRdnaPsFailed, kRdnaVsOk, kRdnaVsFailed, // distinct stage codes (probe only)
    kGraphicsBound,        // SetPipelineState with a final graphics pipeline
    kGraphicsTranslatable, // ... whose VS and PS both translated (still no VkPipeline)
    kRdnaDrawsRequested,   // DrawInstanced calls on the console path (RDNA pipelines): requested, not executed
    kRdnaDrawsRecorded,    // RDNA draws recorded into a command buffer (execution is proven by output)
    kRdnaDrawsDepthIgnored, // ... of which with a depth-stencil view bound that was ignored
    kRdnaDrawsRefused,     // RDNA draws refused (reason logged)
    kFinalPipelines,       // console slot 55 final graphics pipelines (recorded, not executable)
    kClears,               // ClearRenderTargetView recorded (vkCmdClearColorImage)
    kPresentsShown,        // render targets actually presented to a window swapchain
    kDescriptorsUpdated,   // textured draws rewritten at submission (descriptors changed)
    kDescriptorsStale,     // ... that changed but kept the recorded descriptors
    kPresents,             // queue slot 35 present requests (recorded; no display output yet)
    kFrameEventWaits,      // device slot 80 calls (frame event wait, ASSUMED)
    kNullTextures,         // all-zero T#s bound as a texture that samples 0 (hypothesis)
    kGraphicsDrawsSkipped, // bridge draws refused before recording (the list stays valid)
    kRdnaIndexedRequested, // DrawIndexedInstanced on the RDNA path
    kRdnaIndexedRecorded,  // of those, recorded (also counted in rdna_draws_recorded)
    kSrvEncoded,           // texture SRVs whose guest bytes are an RDNA2 T#
    kSrvNotEncoded,        // texture SRVs left with zero bytes (outside the encoder's subset)
    kVsharpEncoded,        // buffer SRVs / UAVs whose guest bytes are an RDNA2 V#
    kVsharpNotEncoded,     // buffer views left with zero bytes (typed, or outside the encoder)
    kTexturesDetiled,      // texture copies detiled from the console's tiled layout (graphics.cpp)
    kCount
};

void add(Counter c, uint64_t n = 1);
// RDNA draw refusals by reason (a string literal, compared by address): printed with the
// counters, every reason with its count, so a run's refusals are known without the rate-limited
// log lines. Reasons past the table's 48 entries are counted as "other".
void note_refusal(const char* why);
uint64_t get(Counter c);
void print_summary();

} // namespace d3d::stats
