// C ABI 3 of the shader translator: RDNA2 machine code to SPIR-V (include/shader/shader_c.h).
#include <shader/shader_c.h>

#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "rdna/decode.hpp"
#include "rdna/resource.hpp"
#include "rdna/translate.hpp"

namespace {

// xsh_rdna_texture as ABI 12 callers read it (no dim): their array stride.
struct TextureAbi12 {
    int32_t image[8];
    int32_t sampler[4];
    uint32_t arrayed;
};
static_assert(sizeof(TextureAbi12) == offsetof(xsh_rdna_texture, dim));
static_assert(XSH_RDNA_OPTIONS_SIZE_12 == offsetof(xsh_rdna_options, tg_size_sgpr));
static_assert(XSH_TEXTURE_VIEW_SIZE_12 >= offsetof(xsh_texture_view, depth) &&
              XSH_TEXTURE_VIEW_SIZE_12 <= sizeof(xsh_texture_view));

struct Owned {
    xsh_rdna_result result{};
    std::vector<uint32_t> words;
    std::string entry_point, message;
    std::vector<xsh_rdna_texture> textures;
    std::vector<TextureAbi12> textures_12; // the result's textures for an ABI 12 caller
    std::vector<xsh_rdna_node> nodes;
};

void copy_message(const std::string& m, char* out, size_t bytes) {
    if (out == nullptr || bytes == 0)
        return;
    const size_t n = m.size() < bytes - 1 ? m.size() : bytes - 1;
    std::memcpy(out, m.data(), n);
    out[n] = 0;
}

} // namespace

extern "C" {

XSH_API uint32_t xsh_rdna_evaluate(const xsh_rdna_node* nodes, uint32_t node_count,
                                   const int32_t* roots, uint32_t root_count,
                                   const uint32_t* user_sgprs, uint32_t user_count,
                                   xsh_read_dword read, void* context, uint32_t* out) {
    if (nodes == nullptr || roots == nullptr || user_sgprs == nullptr || read == nullptr ||
        out == nullptr || node_count > 4096 || root_count > 16 || user_count > 128)
        return XSH_ERROR_ARGUMENT;
    try {
        std::vector<shader::rdna::ExprNode> list;
        list.reserve(node_count);
        for (uint32_t i = 0; i < node_count; ++i)
            list.push_back({nodes[i].op, nodes[i].a, nodes[i].b, nodes[i].c, nodes[i].d, nodes[i].imm});
        const shader::rdna::ReadDword reader = [&](uint64_t address, uint32_t* value) {
            return read(context, address, value) != 0;
        };
        return shader::rdna::evaluate(list, std::span<const int32_t>(roots, root_count),
                                      std::span<const uint32_t>(user_sgprs, user_count), reader, out)
                   ? XSH_OK
                   : XSH_ERROR_TRANSLATION;
    } catch (...) {
        return XSH_ERROR_INTERNAL;
    }
}

XSH_API uint32_t xsh_describe_texture_sized(const uint32_t* d, xsh_texture_view* out,
                                            size_t view_bytes, char* message,
                                            size_t message_bytes) {
    if (d == nullptr || out == nullptr ||
        (view_bytes != XSH_TEXTURE_VIEW_SIZE_12 && view_bytes != sizeof(xsh_texture_view)))
        return XSH_ERROR_ARGUMENT;
    try {
        auto r = shader::rdna::describe_texture(std::span<const uint32_t, 8>(d, 8));
        if (r && r->view_type != 1 && r->view_type != 5 && view_bytes < sizeof(xsh_texture_view))
            r = std::unexpected("T# view type " + std::to_string(r->view_type) +
                                " (3D) needs the ABI 13 xsh_texture_view (depth, view_type)");
        if (!r) {
            copy_message(r.error(), message, message_bytes);
            return XSH_ERROR_UNSUPPORTED;
        }
        const xsh_texture_view v{r->address,  r->format,     r->texel_bytes, r->width, r->height,
                                 {r->swizzle[0], r->swizzle[1], r->swizzle[2], r->swizzle[3]},
                                 r->levels, r->layers, r->arrayed ? 1u : 0u, r->depth,
                                 r->view_type};
        std::memcpy(out, &v, view_bytes); // an ABI 12 caller's struct ends at `arrayed`
        copy_message("", message, message_bytes);
        return XSH_OK;
    } catch (...) {
        return XSH_ERROR_INTERNAL;
    }
}

XSH_API uint32_t xsh_describe_texture(const uint32_t* d, xsh_texture_view* out, char* message,
                                      size_t message_bytes) {
    return xsh_describe_texture_sized(d, out, XSH_TEXTURE_VIEW_SIZE_12, message, message_bytes);
}

XSH_API uint32_t xsh_describe_sampler(const uint32_t* d, xsh_sampler_state* out, char* message,
                                      size_t message_bytes) {
    if (d == nullptr || out == nullptr)
        return XSH_ERROR_ARGUMENT;
    try {
        auto r = shader::rdna::describe_sampler(std::span<const uint32_t, 4>(d, 4));
        if (!r) {
            copy_message(r.error(), message, message_bytes);
            return XSH_ERROR_UNSUPPORTED;
        }
        *out = {r->mag_filter, r->min_filter, r->mipmap_mode,
                {r->address[0], r->address[1], r->address[2]},
                r->min_lod,    r->max_lod,    r->lod_bias,
                r->base_level_only ? 1u : 0u, r->max_anisotropy};
        copy_message("", message, message_bytes);
        return XSH_OK;
    } catch (...) {
        return XSH_ERROR_INTERNAL;
    }
}

XSH_API xsh_rdna_result* xsh_translate_rdna(const void* code, size_t bytes,
                                            const xsh_rdna_options* in) {
    Owned* o = new (std::nothrow) Owned;
    if (o == nullptr)
        return nullptr;
    o->result.base.format = XSH_FORMAT_UNKNOWN;
    try {
        if (code == nullptr || bytes == 0 || (bytes & 3) != 0 || in == nullptr ||
            (in->size != sizeof(xsh_rdna_options) && in->size != XSH_RDNA_OPTIONS_SIZE_12) ||
            in->stage < XSH_RDNA_COMPUTE || in->stage > XSH_RDNA_FRAGMENT) {
            o->result.base.status = XSH_ERROR_ARGUMENT;
            o->message = "bad arguments (null, unaligned code, or bad options)";
        } else {
            std::vector<uint32_t> w(bytes / 4);
            std::memcpy(w.data(), code, bytes);
            auto d = shader::rdna::decode(w);
            if (!d) {
                o->result.base.status = XSH_ERROR_TRANSLATION;
                o->message = "decode failed: " + d.error().message;
            } else {
                for (size_t i = 0; i < d->size(); ++i) // the program ends at its first s_code_end
                    if ((*d)[i].name != nullptr && std::string((*d)[i].name) == "s_code_end") {
                        d->resize(i);
                        break;
                    }
                shader::rdna::ComputeOptions opt;
                opt.stage = in->stage == XSH_RDNA_VERTEX     ? shader::rdna::Stage::vertex
                            : in->stage == XSH_RDNA_FRAGMENT ? shader::rdna::Stage::fragment
                                                             : shader::rdna::Stage::compute;
                opt.push_offset = in->push_offset;
                opt.user_sgprs = in->user_sgprs;
                opt.wave_size = in->wave_size;
                opt.bary_i = static_cast<uint16_t>(in->bary_i);
                opt.bary_j = static_cast<uint16_t>(in->bary_j);
                for (int i = 0; i < 3; ++i) {
                    opt.tgid_sgpr[i] = in->tgid_sgpr[i];
                    opt.local_size[i] = in->local_size[i];
                }
                opt.local_id_vgprs = in->local_id_vgprs;
                opt.va_table_spec_id = in->va_table_spec_id;
                opt.param_copies = in->param_copies;
                const bool abi12 = in->size == XSH_RDNA_OPTIONS_SIZE_12;
                if (!abi12) {
                    opt.tg_size_sgpr = in->tg_size_sgpr;
                    opt.lds_bytes = in->lds_bytes;
                }
                auto r = shader::rdna::translate_stage(*d, opt);
                // Bindings: 2D, 3D (ABI 13: xsh_rdna_texture.dim) and 2D array. ABI 12 callers
                // bind 2D / 2D array views only (xsh_rdna_texture.arrayed): a pair sampled as 3D
                // would get a view of the wrong type, so it is refused for them.
                if (r)
                    for (const auto& t : r->io.textures)
                        if (t.dim != 1 && t.dim != 5 && (t.dim != 2 || abi12)) {
                            r = std::unexpected("texture pair sampled with MIMG dim " +
                                                std::to_string(t.dim) +
                                                (abi12 ? ": only 2D and 2D array bindings in ABI 12"
                                                       : ": only 2D, 3D and 2D array bindings"));
                            break;
                        }
                if (!r) {
                    o->message = std::move(r.error());
                    o->result.base.status = XSH_ERROR_TRANSLATION;
                } else {
                    o->words = std::move(r->spirv);
                    o->entry_point = "main";
                    const auto& io = r->io;
                    o->result.stage = in->stage;
                    o->result.params = io.params;
                    o->result.position = io.position;
                    o->result.smooth = io.smooth;
                    o->result.flat = io.flat;
                    o->result.colors = io.colors;
                    o->result.depth = io.depth;
                    o->result.kills = io.kills;
                    o->result.push_words = io.push_words;
                    o->result.user_sgpr_reads = io.user_sgpr_reads;
                    o->result.flat_copies = io.flat_copies;
                    for (const auto& t : io.textures) {
                        xsh_rdna_texture x{};
                        std::memcpy(x.image, t.image, sizeof x.image);
                        std::memcpy(x.sampler, t.sampler, sizeof x.sampler);
                        x.arrayed = t.arrayed ? 1u : 0u;
                        x.dim = t.dim;
                        o->textures.push_back(x);
                        if (abi12) {
                            TextureAbi12 y{};
                            std::memcpy(&y, &x, sizeof y);
                            o->textures_12.push_back(y);
                        }
                    }
                    for (const auto& n : io.nodes)
                        o->nodes.push_back({n.op, n.a, n.b, n.c, n.d, n.imm});
                    o->result.base.status = XSH_OK;
                }
            }
        }
    } catch (...) {
        o->words.clear();
        o->result.base.status = XSH_ERROR_INTERNAL;
        o->message = "internal error (exception)";
    }
    if (o->result.base.status == XSH_OK) {
        o->result.base.words = o->words.data();
        o->result.base.word_count = o->words.size();
        o->result.base.entry_point = o->entry_point.c_str();
        o->result.texture_count = static_cast<uint32_t>(o->textures.size());
        o->result.textures = o->textures_12.empty()
                                 ? o->textures.data()
                                 : reinterpret_cast<const xsh_rdna_texture*>(o->textures_12.data());
        o->result.node_count = static_cast<uint32_t>(o->nodes.size());
        o->result.nodes = o->nodes.data();
    }
    o->result.base.message = o->message.c_str();
    return &o->result;
}

XSH_API void xsh_rdna_result_free(xsh_rdna_result* result) {
    delete reinterpret_cast<Owned*>(result);
}

} // extern "C"
