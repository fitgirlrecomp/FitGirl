// DXIL frontend: dxil-spirv through its C API (ADR-0006).
#include <dxil_spirv_c.h>

#include <cstring>
#include <memory>
#include <shader/translate.hpp>
#include <type_traits>

namespace shader {
namespace {

const RootBinding* find_root(const Options* o, RootKind kind, const dxil_spv_d3d_binding* d) {
    for (const auto& r : o->root)
        if ((r.kind == kind || (kind == RootKind::srv && r.kind == RootKind::table_srv) ||
             (kind == RootKind::uav && r.kind == RootKind::table_uav) ||
             (kind == RootKind::srv && r.kind == RootKind::texture_2d)) &&
            r.space == d->register_space && r.reg == d->register_index && d->range_size == 1)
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
    if (r->kind == RootKind::texture_2d) {
        if (d->stage != DXIL_SPV_STAGE_PIXEL || d->alignment ||
            d->kind != DXIL_SPV_RESOURCE_KIND_TEXTURE_2D)
            return DXIL_SPV_FALSE;
        v->buffer_binding.set = 0;
        v->buffer_binding.binding = r->index;
        v->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
    } else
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
    v->buffer_binding.descriptor_type = d->alignment != 0
                                            ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO
                                            : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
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

bool semantic(const char* a, const char* b) {
    if (!a || !b)
        return false;
    while (*a && *b) {
        char c = *a++, d = *b++;
        if (c >= 'a' && c <= 'z')
            c -= 32;
        if (d >= 'a' && d <= 'z')
            d -= 32;
        if (c != d)
            return false;
    }
    return *a == *b;
}
uint32_t signature_word(const std::byte* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
bool graphics_signatures(std::span<const std::byte> blob, uint32_t stage) {
    if (blob.size() < 32)
        return false;
    const uint32_t parts = signature_word(blob.data() + 28);
    if (parts > 64 || parts > (blob.size() - 32) / 4)
        return false;
    uint32_t signatures = 0;
    for (uint32_t i = 0; i < parts; ++i) {
        const uint32_t at = signature_word(blob.data() + 32 + 4 * i);
        if (at > blob.size() || blob.size() - at < 8)
            return false;
        const auto* h = blob.data() + at;
        const bool input = std::memcmp(h, "ISG1", 4) == 0, output = std::memcmp(h, "OSG1", 4) == 0;
        if (!input && !output)
            continue;
        const uint32_t bytes = signature_word(h + 4);
        if (bytes > blob.size() - at - 8 || bytes < 8)
            return false;
        const auto* p = h + 8;
        const uint32_t count = signature_word(p);
        if (count > 8 || count > (bytes - 8) / 32)
            return false;
        uint32_t seen = 0;
        for (uint32_t j = 0; j < count; ++j) {
            const auto* r = p + 8 + 32 * j;
            const uint32_t name = signature_word(r + 4);
            if (signature_word(r) || name >= bytes || signature_word(r + 8) ||
                signature_word(r + 16) != 3)
                return false;
            uint32_t length = 0;
            while (length < bytes - name && length <= 64 && p[name + length] != std::byte{})
                ++length;
            if (length == bytes - name || length > 64)
                return false;
            const char* text = reinterpret_cast<const char*>(p + name);
            const uint32_t mask = uint32_t(r[24]) & 15;
            uint32_t bit = 0;
            if (stage == 1 && input) {
                if (semantic(text, "POSITION") && mask == 3)
                    bit = 1;
                else if (semantic(text, "TEXCOORD") && mask == 3)
                    bit = 2;
            } else if (output && stage == 16) {
                if (semantic(text, "SV_Target") && mask == 15 && !signature_word(r + 20))
                    bit = 4;
            } else {
                if (semantic(text, "SV_Position") && mask == 15 && signature_word(r + 12) == 1)
                    bit = 1;
                else if (semantic(text, "TEXCOORD") && mask == 3 && !signature_word(r + 12))
                    bit = 2;
            }
            if (!bit || (seen & bit))
                return false;
            seen |= bit;
        }
        const uint32_t required = stage == 1 ? 3 : input ? 2 : 4;
        if ((seen & required) != required || (stage == 16 && output && seen != 4))
            return false;
        const uint32_t bit = input ? 1 : 2;
        if (signatures & bit)
            return false;
        signatures |= bit;
    }
    return signatures == 3;
}

dxil_spv_bool graphics_vertex_input(void*, const dxil_spv_d3d_vertex_input* d,
                                    dxil_spv_vulkan_vertex_input* v) {
    if (d->semantic_index || d->rows != 1)
        return DXIL_SPV_FALSE;
    if (semantic(d->semantic, "POSITION"))
        v->location = 0;
    else if (semantic(d->semantic, "TEXCOORD"))
        v->location = 1;
    else
        return DXIL_SPV_FALSE;
    return DXIL_SPV_TRUE;
}
dxil_spv_bool graphics_varying(void*, const dxil_spv_d3d_shader_stage_io* d,
                               dxil_spv_vulkan_shader_stage_io* v) {
    if (d->semantic_index || !semantic(d->semantic, "TEXCOORD"))
        return DXIL_SPV_FALSE;
    v->location = 0;
    v->component = 0;
    v->flags = 0;
    return DXIL_SPV_TRUE;
}
dxil_spv_bool root_sampler(void* o, const dxil_spv_d3d_binding* d, dxil_spv_vulkan_binding* v) {
    const auto* r = find_root(static_cast<const Options*>(o), RootKind::sampler, d);
    if (!r || d->stage != DXIL_SPV_STAGE_PIXEL)
        return DXIL_SPV_FALSE;
    v->set = 0;
    v->binding = r->index;
    v->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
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

std::expected<Spirv, Error> translate_dxil(std::span<const std::byte> blob,
                                           const Options& options) {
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

    const auto source_stage = dxil_spv_parsed_blob_get_shader_stage(parsed);
    const uint32_t stage = source_stage == DXIL_SPV_STAGE_VERTEX    ? 1
                           : source_stage == DXIL_SPV_STAGE_PIXEL   ? 16
                           : source_stage == DXIL_SPV_STAGE_COMPUTE ? 32
                                                                    : 0;
    if (options.graphics_stage && options.graphics_stage != stage)
        return fail("graphics shader stage mismatch");
    if (options.graphics_stage && !graphics_signatures(blob, stage))
        return fail("unsupported graphics signature types/semantics");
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
        dxil_spv_converter_set_sampler_remapper(converter, &root_sampler, user);
    } else {
        dxil_spv_converter_set_srv_remapper(converter, &map_srv, nullptr);
        dxil_spv_converter_set_uav_remapper(converter, &map_uav, nullptr);
    }
    if (options.graphics_stage) {
        if (!options.use_root_bindings)
            return fail("graphics requires explicit resource bindings");
        if (stage == 1) {
            dxil_spv_converter_set_vertex_input_remapper(converter, &graphics_vertex_input, &log);
            dxil_spv_converter_set_stage_output_remapper(converter, &graphics_varying, &log);
        } else
            dxil_spv_converter_set_stage_input_remapper(converter, &graphics_varying, &log);
    }
    dxil_spv_converter_set_xbox_va_table_spec_id(converter, options.va_table_spec_id);

    if (dxil_spv_converter_run(converter) != DXIL_SPV_SUCCESS)
        return fail("conversion failed");
    dxil_spv_compiled_spirv compiled{};
    if (dxil_spv_converter_get_compiled_spirv(converter, &compiled) != DXIL_SPV_SUCCESS ||
        compiled.size % 4 != 0)
        return fail("no SPIR-V produced");
    Spirv out;
    out.stage = stage;
    out.words.resize(compiled.size / 4);
    std::memcpy(out.words.data(), compiled.data, compiled.size);
    // The C API's compiled_entry_point names the source function. The emitter may rename
    // its Vulkan entry (currently "main"). Read the actual OpEntryPoint, never conflate them.
    for (size_t at = 5; at < out.words.size();) {
        const uint32_t n = out.words[at] >> 16, op = out.words[at] & 65535;
        if (!n || n > out.words.size() - at)
            return fail("malformed emitted SPIR-V");
        if (op == 15) {
            if (n < 4 || !out.entry_point.empty())
                return fail("ambiguous emitted entry point");
            const uint32_t model = out.words[at + 1];
            const uint32_t actual = model == 0 ? 1 : model == 4 ? 16 : model == 5 ? 32 : 0;
            if (stage && actual != stage)
                return fail("emitted stage mismatch");
            const char* name = reinterpret_cast<const char*>(out.words.data() + at + 3);
            size_t length = 0;
            while (length < (n - 3) * 4 && name[length])
                ++length;
            if (length == (n - 3) * 4)
                return fail("unterminated emitted entry name");
            out.entry_point.assign(name, length);
        }
        at += n;
    }
    if (out.entry_point.empty())
        return fail("missing emitted entry point");
    return out;
}

} // namespace shader
