#include "stats.hpp"

#include <rt/diag.hpp>

namespace d3d::stats {
namespace {
constinit uint64_t g_counters[kCount] = {};
constexpr const char* kNames[kCount] = {"lists_created",
                                        "lists_closed",
                                        "console_syncs",
                                        "full_barriers",
                                        "fence_signals_cpu",
                                        "fence_waits_blocking",
                                        "fence_wait_threads",
                                        "queue_submits",
                                        "views_null",
                                        "views_at_address",
                                        "views_buffer",
                                        "views_texture",
                                        "samplers",
                                        "dispatches",
                                        "compute_pipelines",
                                        "isa_pipelines",
                                        "isa_graphics_pipelines",
                                        "descriptor_copies",
                                        "shaders_translated",
                                        "shaders_failed",
                                        "shader_translate_us",
                                        "unresolved_list_ops",
                                        "texture_layout_transitions",
                                        "rdna_ps_ok",
                                        "rdna_ps_failed",
                                        "rdna_vs_ok",
                                        "rdna_vs_failed",
                                        "graphics_bound",
                                        "graphics_translatable",
                                        "rdna_draws_requested",
                                        "rdna_draws_recorded",
                                        "rdna_draws_depth_ignored",
                                        "rdna_draws_refused",
                                        "final_pipelines",
                                        "clears",
                                        "presents_shown",
                                        "descriptors_updated_at_submit",
                                        "descriptors_stale_at_submit",
                                        "presents",
                                        "frame_event_waits",
                                        "null_textures",
                                        "graphics_draws_skipped",
                                        "rdna_indexed_requested",
                                        "rdna_indexed_recorded",
                                        "srv_tsharp_encoded",
                                        "srv_tsharp_not_encoded",
                                        "buffer_vsharp_encoded",
                                        "buffer_vsharp_not_encoded"};
static_assert(sizeof(kNames) / sizeof(kNames[0]) == kCount, "one name per counter, in enum order");
} // namespace

void add(Counter c, uint64_t n) {
    __atomic_add_fetch(&g_counters[c], n, __ATOMIC_RELAXED);
}

uint64_t get(Counter c) {
    return __atomic_load_n(&g_counters[c], __ATOMIC_RELAXED);
}

// Several lines: rt::Line holds 512 bytes, and one line silently dropped the later counters.
void print_summary() {
    constexpr unsigned kPerLine = 8;
    for (unsigned first = 0; first < kCount; first += kPerLine) {
        rt::Line l;
        l.str("d3d12_xs.dll: stats");
        for (unsigned i = first; i < kCount && i < first + kPerLine; ++i)
            l.str(" ").str(kNames[i]).str("=").dec(__atomic_load_n(&g_counters[i], __ATOMIC_RELAXED));
        l.emit();
    }
}

} // namespace d3d::stats
