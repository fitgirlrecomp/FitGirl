// DXIL frontend: dxil-spirv through its C API (ADR-0006).
#include <shader/translate.hpp>

#include <dxil_spirv_c.h>

#include <cstring>
#include <memory>
#include <type_traits>

namespace shader {
namespace {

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
    dxil_spv_converter_set_srv_remapper(converter, &map_srv, nullptr);
    dxil_spv_converter_set_uav_remapper(converter, &map_uav, nullptr);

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
