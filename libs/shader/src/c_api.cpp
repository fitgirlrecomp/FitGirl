// C ABI over shader::translate (include/shader/shader_c.h).
#include <shader/shader_c.h>

#include <cstring>
#include <new>
#include <shader/translate.hpp>
#include <string>
#include <vector>

namespace {

// One allocation owns everything a result points to.
struct Owned {
    xsh_result result{};
    std::vector<uint32_t> words;
    std::string entry_point, message;
    uint32_t stage = 0;
};

uint32_t format_code(shader::SourceFormat f) {
    switch (f) {
    case shader::SourceFormat::dxil:
        return XSH_FORMAT_DXIL;
    case shader::SourceFormat::dxbc:
        return XSH_FORMAT_DXBC;
    case shader::SourceFormat::unknown:
        break;
    }
    return XSH_FORMAT_UNKNOWN;
}

} // namespace

extern "C" {

XSH_API uint32_t xsh_abi_version(void) {
    return XSH_ABI_VERSION;
}

XSH_API xsh_result* xsh_translate_with(const void* blob, size_t size, const xsh_options* options);

XSH_API xsh_result* xsh_translate(const void* blob, size_t size) {
    return xsh_translate_with(blob, size, nullptr);
}

static xsh_result* translate_impl(const void* blob, size_t size, const xsh_options* in,
                                  uint32_t graphics_stage) {
    Owned* o = new (std::nothrow) Owned;
    if (o == nullptr)
        return nullptr;
    try {
        if (blob == nullptr || size == 0) {
            o->result.status = XSH_ERROR_ARGUMENT;
            o->message = "null or empty shader blob";
        } else {
            const auto bytes = std::span(static_cast<const std::byte*>(blob), size);
            o->result.format = format_code(shader::inspect(bytes).format);
            shader::Options opts;
            opts.graphics_stage = graphics_stage;
            if (in != nullptr && in->size >= sizeof(xsh_options)) {
                opts.va_table_spec_id = in->va_table_spec_id;
                if (in->bindings != nullptr || in->root_descriptor_count != 0 ||
                    in->root_constant_words != 0) {
                    opts.use_root_bindings = true;
                    opts.root_descriptors = in->root_descriptor_count;
                    opts.root_constant_words = in->root_constant_words;
                    for (uint32_t i = 0; in->bindings != nullptr && i < in->binding_count; ++i) {
                        const auto& b = in->bindings[i];
                        opts.root.push_back({static_cast<shader::RootKind>(b.kind), b.space, b.reg,
                                             b.index, b.words});
                    }
                }
            }
            auto r = shader::translate(bytes, opts);
            if (r) {
                o->words = std::move(r->words);
                o->entry_point = std::move(r->entry_point);
                o->stage = r->stage;
                o->result.status = XSH_OK;
            } else {
                o->message = std::move(r.error().message);
                o->result.status = o->result.format == XSH_FORMAT_DXIL ? XSH_ERROR_TRANSLATION
                                                                       : XSH_ERROR_UNSUPPORTED;
            }
        }
    } catch (...) {
        o->words.clear();
        o->result.status = XSH_ERROR_INTERNAL;
        o->message = "internal error (exception)";
    }
    if (o->result.status == XSH_OK) {
        o->result.words = o->words.data();
        o->result.word_count = o->words.size();
        o->result.entry_point = o->entry_point.c_str();
    }
    o->result.message = o->message.c_str();
    return &o->result;
}

XSH_API xsh_result* xsh_translate_with(const void* blob, size_t size, const xsh_options* in) {
    return translate_impl(blob, size, in, 0);
}
XSH_API xsh_result* xsh_translate_graphics(const void* blob, size_t size, const xsh_options* in,
                                           uint32_t stage) {
    if (stage != 1 && stage != 16)
        return nullptr;
    return translate_impl(blob, size, in, stage);
}
XSH_API uint32_t xsh_result_stage(const xsh_result* result) {
    return result ? reinterpret_cast<const Owned*>(result)->stage : 0;
}

XSH_API void xsh_result_free(xsh_result* result) {
    // result is the first member of Owned.
    delete reinterpret_cast<Owned*>(result);
}

} // extern "C"
