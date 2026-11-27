// C ABI over shader::translate (include/shader/shader_c.h).
#include <shader/shader_c.h>
#include <shader/translate.hpp>

#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace {

// One allocation owns everything a result points to.
struct Owned {
    xsh_result result{};
    std::vector<uint32_t> words;
    std::string entry_point, message;
};

uint32_t format_code(shader::SourceFormat f) {
    switch (f) {
    case shader::SourceFormat::dxil: return XSH_FORMAT_DXIL;
    case shader::SourceFormat::dxbc: return XSH_FORMAT_DXBC;
    case shader::SourceFormat::unknown: break;
    }
    return XSH_FORMAT_UNKNOWN;
}

} // namespace

extern "C" {

XSH_API uint32_t xsh_abi_version(void) {
    return XSH_ABI_VERSION;
}

XSH_API xsh_result* xsh_translate(const void* blob, size_t size) {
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
            auto r = shader::translate(bytes, shader::Options{});
            if (r) {
                o->words = std::move(r->words);
                o->entry_point = std::move(r->entry_point);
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

XSH_API void xsh_result_free(xsh_result* result) {
    // result is the first member of Owned.
    delete reinterpret_cast<Owned*>(result);
}

} // extern "C"
