// DXIL frontend: dxil-spirv through its C API (ADR-0006).
#include <shader/translate.hpp>

#include <dxil_spirv_c.h>

#include <cstring>
#include <memory>
#include <type_traits>

namespace shader {
namespace {

const RootBinding* find_root(const Options* o, RootKind kind, const dxil_spv_d3d_binding* d) {
    for (const auto& r : o->root)
        if ((r.kind == kind || (kind == RootKind::srv && r.kind == RootKind::table_srv) ||
             (kind == RootKind::uav && r.kind == RootKind::table_uav)) && r.space == d->register_space && r.reg == d->register_index &&
            d->range_size == 1)
            return &r;
    return nullptr;
}

void root_descriptor(dxil_spv_vulkan_binding& b, const RootBinding& r) {
    if (r.kind == RootKind::table_srv || r.kind == RootKind::table_uav) {
        b.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
        b.set = 0;
        b.binding = r.index;
    } else {
        b.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS;
        b.root_constant_index = r.index;
    }
}

dxil_spv_bool root_srv(void* o, const dxil_spv_d3d_binding* d, dxil_spv_srv_vulkan_binding* v) {
    const RootBinding* r = find_root(static_cast<const Options*>(o), RootKind::srv, d);
    if (r == nullptr || (r->kind == RootKind::table_srv && d->alignment == 0))
        return DXIL_SPV_FALSE;
    root_descriptor(v->buffer_binding, *r);
    return DXIL_SPV_TRUE;
}
dxil_spv_bool root_uav(void* o, const dxil_spv_uav_d3d_binding* d, dxil_spv_uav_vulkan_binding* v) {
    const RootBinding* r =
        find_root(static_cast<const Options*>(o), RootKind::uav, &d->d3d_binding);
    if (r == nullptr || d->has_counter ||
        (r->kind == RootKind::table_uav && d->d3d_binding.alignment == 0))
        return DXIL_SPV_FALSE;
    root_descriptor(v->buffer_binding, *r);
    return DXIL_SPV_TRUE;
}
dxil_spv_bool root_cbv(void* o, const dxil_spv_d3d_binding* d, dxil_spv_cbv_vulkan_binding* v) {
    const auto* opts = static_cast<const Options*>(o);
    if (const RootBinding* r = find_root(opts, RootKind::constants, d)) {
        v->push_constant = DXIL_SPV_TRUE;
        v->vulkan.push_constant.offset_in_words = r->index;
        return DXIL_SPV_TRUE;
    }
    if (const RootBinding* r = find_root(opts, RootKind::cbv, d)) {
        v->push_constant = DXIL_SPV_FALSE;
        root_descriptor(v->vulkan.uniform_binding, *r);
        return DXIL_SPV_TRUE;
    }
    return DXIL_SPV_FALSE;
}

dxil_spv_bool map_srv(void*, const dxil_spv_d3d_binding* d, dxil_spv_srv_vulkan_binding* v) {
    v->buffer_binding.set = d->register_space;
    v->buffer_binding.binding = d->register_index;
    v->buffer_binding.descriptor_type =
        d->alignment != 0 ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
    return DXIL_SPV_TRUE;
}

dxil_spv_bool map_uav(void*, const dxil_spv_uav_d3d_binding* d, dxil_spv_uav_vulkan_binding* v) {
    v->buffer_binding.set = d->d3d_binding.register_space;
    v->buffer_binding.binding = 64 + d->d3d_binding.register_index;
    v->buffer_binding.descriptor_type = d->d3d_binding.alignment != 0
                                            ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO
                                            : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
    return DXIL_SPV_TRUE;
}

void collect_log(void* userdata, dxil_spv_log_level level, const char* message) {
    if (level == DXIL_SPV_LOG_LEVEL_DEBUG)
        return;
    auto& out = *static_cast<std::string*>(userdata);
    if (!out.empty() && out.back() != '\n')
        out += '\n';
    out += message;
}

// dxil-spirv keeps per-thread allocator and log state: scope them to one translation.
struct ThreadScope {
    explicit ThreadScope(std::string* log) {
        dxil_spv_begin_thread_allocator_context();
        dxil_spv_set_thread_log_callback(&collect_log, log);
    }
    ~ThreadScope() {
        dxil_spv_set_thread_log_callback(nullptr, nullptr);
        dxil_spv_end_thread_allocator_context();
    }
};

} // namespace

std::expected<Spirv, Error> translate_dxil(std::span<const std::byte> blob, const Options& options) {
    std::string log;
    ThreadScope scope(&log);
    auto fail = [&](const char* what) {
        std::string m = what;
        if (!log.empty())
            m += ": " + log;
        while (!m.empty() && m.back() == '\n')
            m.pop_back();
        return std::unexpected(Error{m});
    };

    dxil_spv_parsed_blob parsed = nullptr;
    if (dxil_spv_parse_dxil_blob(blob.data(), blob.size(), &parsed) != DXIL_SPV_SUCCESS)
        return fail("DXIL parse failed");
    std::unique_ptr<std::remove_pointer_t<dxil_spv_parsed_blob>, void (*)(dxil_spv_parsed_blob)>
        parsed_owner(parsed, &dxil_spv_parsed_blob_free);

    dxil_spv_converter converter = nullptr;
    if (dxil_spv_create_converter(parsed, &converter) != DXIL_SPV_SUCCESS)
        return fail("converter creation failed");
    std::unique_ptr<std::remove_pointer_t<dxil_spv_converter>, void (*)(dxil_spv_converter)>
        converter_owner(converter, &dxil_spv_converter_free);

    dxil_spv_option_ssbo_alignment align{{DXIL_SPV_OPTION_SSBO_ALIGNMENT}, options.ssbo_alignment};
    dxil_spv_converter_add_option(converter, &align.base);
    if (options.use_root_bindings) {
        void* user = const_cast<Options*>(&options);
        dxil_spv_option_physical_storage_buffer bda{{DXIL_SPV_OPTION_PHYSICAL_STORAGE_BUFFER},
                                                    DXIL_SPV_TRUE};
        dxil_spv_converter_add_option(converter, &bda.base);
        dxil_spv_converter_set_root_descriptor_count(converter, options.root_descriptors);
        dxil_spv_converter_set_root_constant_word_count(converter, options.root_constant_words);
        dxil_spv_converter_set_srv_remapper(converter, &root_srv, user);
        dxil_spv_converter_set_uav_remapper(converter, &root_uav, user);
        dxil_spv_converter_set_cbv_remapper(converter, &root_cbv, user);
    } else {
        dxil_spv_converter_set_srv_remapper(converter, &map_srv, nullptr);
        dxil_spv_converter_set_uav_remapper(converter, &map_uav, nullptr);
    }
    dxil_spv_converter_set_xbox_va_table_spec_id(converter, options.va_table_spec_id);

    if (dxil_spv_converter_run(converter) != DXIL_SPV_SUCCESS)
        return fail("conversion failed");
    dxil_spv_compiled_spirv compiled{};
    if (dxil_spv_converter_get_compiled_spirv(converter, &compiled) != DXIL_SPV_SUCCESS ||
        compiled.size % 4 != 0)
        return fail("no SPIR-V produced");
    Spirv out;
    out.words.resize(compiled.size / 4);
    std::memcpy(out.words.data(), compiled.data, compiled.size);
    const char* entry = nullptr;
    out.entry_point =
        dxil_spv_converter_get_compiled_entry_point(converter, &entry) == DXIL_SPV_SUCCESS && entry
            ? entry
            : "main";
    return out;
}

} // namespace shader
