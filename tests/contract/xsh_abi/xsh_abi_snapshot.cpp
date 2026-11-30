// xsh_abi_snapshot: the xshader C ABI (libs/shader/include/shader/shader_c.h) as one line per fact:
// XSH_ABI_VERSION, the XSH_ constants, enum values, struct sizes / alignments / field offsets and
// types, exported function and callback signatures. The golden copy (xsh_abi.golden next to this
// file) is what d3d12_xs (Vulkan) builds against: a change of any line without an XSH_ABI_VERSION
// bump fails (ADR-0001 section 3.5, docs/decisions/contract-tests.md).
//
//   xsh_abi_snapshot --dump                          the snapshot of the header this was built with
//   xsh_abi_snapshot --check GOLDEN [--header H]     0: equal; 1: changed (with what to do); 2: usage
//
// --check also scans the header's text (H, default the one compiled in) for declarations the
// snapshot does not list: a new function, struct, field, enum value, callback or XSH_ constant has
// to be added to snapshot() below, so it cannot bypass the guard by being absent from this file.
// Types and offsets come from the compiler (decltype / offsetof), not from hand-written strings.
#include <shader/shader_c.h>

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace {

template <class T> constexpr const char* kStructName = nullptr;
#define XSH_STRUCT(s) template <> constexpr const char* kStructName<s> = #s;
XSH_STRUCT(xsh_result)
XSH_STRUCT(xsh_root_binding)
XSH_STRUCT(xsh_options)
XSH_STRUCT(xsh_rdna_options)
XSH_STRUCT(xsh_rdna_node)
XSH_STRUCT(xsh_rdna_texture)
XSH_STRUCT(xsh_rdna_result)
XSH_STRUCT(xsh_texture_view)
XSH_STRUCT(xsh_sampler_state)
#undef XSH_STRUCT

// ABI spelling of a type: u32 / i32 / u64 / f32 / char / void, struct names, *, const, [N] and
// R(A, ...). Integers by width and signedness (size_t and uint64_t are both u64 on x86-64 SysV and
// on the LLP64 PE build, which the ABI relies on).
template <class T> struct TypeName {
    static std::string get() {
        if constexpr (std::is_void_v<T>)
            return "void";
        else if constexpr (std::is_same_v<T, char>)
            return "char";
        else if constexpr (std::is_floating_point_v<T>)
            return "f" + std::to_string(8 * sizeof(T));
        else if constexpr (std::is_integral_v<T>)
            return (std::is_signed_v<T> ? "i" : "u") + std::to_string(8 * sizeof(T));
        else {
            static_assert(kStructName<T> != nullptr, "a type without an ABI name: add XSH_STRUCT");
            return kStructName<T>;
        }
    }
};
template <class T> struct TypeName<const T> {
    static std::string get() { return "const " + TypeName<T>::get(); }
};
template <class T> struct TypeName<T*> {
    static std::string get() { return TypeName<T>::get() + "*"; }
};
template <class T, size_t N> struct TypeName<T[N]> {
    static std::string get() { return TypeName<T>::get() + "[" + std::to_string(N) + "]"; }
};
template <class R, class... A> struct TypeName<R(A...)> {
    static std::string get() {
        std::string s = TypeName<R>::get() + "(";
        const char* sep = "";
        ((s += sep, s += TypeName<A>::get(), sep = ", "), ...);
        return s + ")";
    }
};

std::vector<std::string> snapshot() {
    std::vector<std::string> out;
    auto add = [&](std::string line) { out.push_back(std::move(line)); };
    add("abi " + std::to_string(XSH_ABI_VERSION));
#define CONST(c) add(std::string("const " #c " ") + std::to_string(c))
    CONST(XSH_RDNA_OPTIONS_SIZE_12);
    CONST(XSH_MAX_TEXTURES);
    CONST(XSH_TEXTURE_VIEW_SIZE_12);
#undef CONST
#define ENUM(e, v)                                                                                 \
    add(std::string("enum " #e "." #v " ") + std::to_string(static_cast<long long>(v)))
#define ENUM_TYPE(e) add(std::string("enum " #e " size ") + std::to_string(sizeof(e)))
    ENUM_TYPE(xsh_status);
    ENUM(xsh_status, XSH_OK);
    ENUM(xsh_status, XSH_ERROR_ARGUMENT);
    ENUM(xsh_status, XSH_ERROR_UNSUPPORTED);
    ENUM(xsh_status, XSH_ERROR_TRANSLATION);
    ENUM(xsh_status, XSH_ERROR_INTERNAL);
    ENUM_TYPE(xsh_format);
    ENUM(xsh_format, XSH_FORMAT_UNKNOWN);
    ENUM(xsh_format, XSH_FORMAT_DXIL);
    ENUM(xsh_format, XSH_FORMAT_DXBC);
    ENUM_TYPE(xsh_root_kind);
    ENUM(xsh_root_kind, XSH_ROOT_CONSTANTS);
    ENUM(xsh_root_kind, XSH_ROOT_CBV);
    ENUM(xsh_root_kind, XSH_ROOT_SRV);
    ENUM(xsh_root_kind, XSH_ROOT_UAV);
    ENUM(xsh_root_kind, XSH_TABLE_SRV);
    ENUM(xsh_root_kind, XSH_TABLE_UAV);
    ENUM(xsh_root_kind, XSH_TEXTURE_2D);
    ENUM(xsh_root_kind, XSH_SAMPLER);
    ENUM_TYPE(xsh_rdna_stage);
    ENUM(xsh_rdna_stage, XSH_RDNA_COMPUTE);
    ENUM(xsh_rdna_stage, XSH_RDNA_VERTEX);
    ENUM(xsh_rdna_stage, XSH_RDNA_FRAGMENT);
#undef ENUM
#undef ENUM_TYPE
#define STRUCT(s)                                                                                  \
    add(std::string("struct " #s " size ") + std::to_string(sizeof(s)) + " align " +              \
        std::to_string(alignof(s)))
#define FIELD(s, f)                                                                                \
    add(std::string("field " #s "." #f " ") + std::to_string(offsetof(s, f)) + " " +              \
        TypeName<decltype(s::f)>::get())
    STRUCT(xsh_result);
    FIELD(xsh_result, status);
    FIELD(xsh_result, format);
    FIELD(xsh_result, words);
    FIELD(xsh_result, word_count);
    FIELD(xsh_result, entry_point);
    FIELD(xsh_result, message);
    STRUCT(xsh_root_binding);
    FIELD(xsh_root_binding, kind);
    FIELD(xsh_root_binding, space);
    FIELD(xsh_root_binding, reg);
    FIELD(xsh_root_binding, index);
    FIELD(xsh_root_binding, words);
    STRUCT(xsh_options);
    FIELD(xsh_options, size);
    FIELD(xsh_options, va_table_spec_id);
    FIELD(xsh_options, root_descriptor_count);
    FIELD(xsh_options, root_constant_words);
    FIELD(xsh_options, bindings);
    FIELD(xsh_options, binding_count);
    STRUCT(xsh_rdna_options);
    FIELD(xsh_rdna_options, size);
    FIELD(xsh_rdna_options, stage);
    FIELD(xsh_rdna_options, push_offset);
    FIELD(xsh_rdna_options, user_sgprs);
    FIELD(xsh_rdna_options, wave_size);
    FIELD(xsh_rdna_options, bary_i);
    FIELD(xsh_rdna_options, bary_j);
    FIELD(xsh_rdna_options, tgid_sgpr);
    FIELD(xsh_rdna_options, local_size);
    FIELD(xsh_rdna_options, local_id_vgprs);
    FIELD(xsh_rdna_options, va_table_spec_id);
    FIELD(xsh_rdna_options, param_copies);
    FIELD(xsh_rdna_options, tg_size_sgpr);
    FIELD(xsh_rdna_options, lds_bytes);
    STRUCT(xsh_rdna_node);
    FIELD(xsh_rdna_node, op);
    FIELD(xsh_rdna_node, a);
    FIELD(xsh_rdna_node, b);
    FIELD(xsh_rdna_node, c);
    FIELD(xsh_rdna_node, d);
    FIELD(xsh_rdna_node, imm);
    STRUCT(xsh_rdna_texture);
    FIELD(xsh_rdna_texture, image);
    FIELD(xsh_rdna_texture, sampler);
    FIELD(xsh_rdna_texture, arrayed);
    FIELD(xsh_rdna_texture, dim);
    STRUCT(xsh_rdna_result);
    FIELD(xsh_rdna_result, base);
    FIELD(xsh_rdna_result, stage);
    FIELD(xsh_rdna_result, params);
    FIELD(xsh_rdna_result, position);
    FIELD(xsh_rdna_result, smooth);
    FIELD(xsh_rdna_result, flat);
    FIELD(xsh_rdna_result, colors);
    FIELD(xsh_rdna_result, depth);
    FIELD(xsh_rdna_result, kills);
    FIELD(xsh_rdna_result, push_words);
    FIELD(xsh_rdna_result, texture_count);
    FIELD(xsh_rdna_result, textures);
    FIELD(xsh_rdna_result, node_count);
    FIELD(xsh_rdna_result, nodes);
    FIELD(xsh_rdna_result, user_sgpr_reads);
    FIELD(xsh_rdna_result, flat_copies);
    STRUCT(xsh_texture_view);
    FIELD(xsh_texture_view, address);
    FIELD(xsh_texture_view, format);
    FIELD(xsh_texture_view, texel_bytes);
    FIELD(xsh_texture_view, width);
    FIELD(xsh_texture_view, height);
    FIELD(xsh_texture_view, swizzle);
    FIELD(xsh_texture_view, levels);
    FIELD(xsh_texture_view, layers);
    FIELD(xsh_texture_view, arrayed);
    FIELD(xsh_texture_view, depth);
    FIELD(xsh_texture_view, view_type);
    STRUCT(xsh_sampler_state);
    FIELD(xsh_sampler_state, mag_filter);
    FIELD(xsh_sampler_state, min_filter);
    FIELD(xsh_sampler_state, mipmap_mode);
    FIELD(xsh_sampler_state, address);
    FIELD(xsh_sampler_state, min_lod);
    FIELD(xsh_sampler_state, max_lod);
    FIELD(xsh_sampler_state, lod_bias);
    FIELD(xsh_sampler_state, base_level_only);
    FIELD(xsh_sampler_state, max_anisotropy);
#undef STRUCT
#undef FIELD
#define TYPEDEF(t) add(std::string("typedef " #t " ") + TypeName<t>::get())
    TYPEDEF(xsh_read_dword);
#undef TYPEDEF
#define FUNC(f) add(std::string("func " #f " ") + TypeName<std::remove_pointer_t<decltype(&f)>>::get())
    FUNC(xsh_abi_version);
    FUNC(xsh_translate);
    FUNC(xsh_result_free);
    FUNC(xsh_translate_with);
    FUNC(xsh_translate_graphics);
    FUNC(xsh_result_stage);
    FUNC(xsh_translate_rdna);
    FUNC(xsh_rdna_result_free);
    FUNC(xsh_rdna_evaluate);
    FUNC(xsh_describe_texture);
    FUNC(xsh_describe_texture_sized);
    FUNC(xsh_describe_sampler);
#undef FUNC
    return out;
}

// "kind name" of a snapshot line ("field xsh_result.status", "func xsh_translate", ...).
std::string key(const std::string& line) {
    std::istringstream s(line);
    std::string kind, name;
    s >> kind >> name;
    return kind + " " + name;
}

std::string strip_comments(const std::string& text) {
    static const std::regex comment(R"(/\*[\s\S]*?\*/|//[^\n]*)");
    return std::regex_replace(text, comment, " ");
}

// The declarations of a shader_c.h text, as snapshot keys.
std::set<std::string> header_keys(const std::string& raw) {
    const std::string text = strip_comments(raw);
    // Declarations are matched without the preprocessor lines (#define XSH_API __declspec(...)).
    const std::string code = std::regex_replace(text, std::regex(R"((^|\n)\s*#[^\n]*)"), "\n");
    std::set<std::string> keys;
    auto each_in = [&](const std::string& in, const char* pattern, auto&& f) {
        const std::regex re(pattern);
        for (std::sregex_iterator i(in.begin(), in.end(), re), end; i != end; ++i)
            f(*i);
    };
    auto each = [&](const char* pattern, auto&& f) { each_in(code, pattern, f); };
    static const std::regex last_name(R"((\w+)\s*(\[[^\]]*\])?\s*$)");
    each(R"(XSH_API[^;(]*?\b(\w+)\s*\()", [&](const std::smatch& m) { keys.insert("func " + m.str(1)); });
    each_in(text, R"(#\s*define\s+(XSH_\w+))", [&](const std::smatch& m) {
        const std::string n = m.str(1);
        if (n == "XSH_ABI_VERSION")
            keys.insert("abi " + std::to_string(XSH_ABI_VERSION));
        else if (n != "XSH_API")
            keys.insert("const " + n);
    });
    each(R"(typedef\s+[^;{]*\(\s*\*\s*(\w+)\s*\)\s*\()", [&](const std::smatch& m) {
        keys.insert("typedef " + m.str(1));
    });
    each(R"(enum\s+(\w+)\s*\{([^}]*)\})", [&](const std::smatch& m) {
        keys.insert("enum " + m.str(1));
        std::istringstream body(m.str(2));
        for (std::string item; std::getline(body, item, ',');) {
            std::smatch n;
            if (std::regex_search(item, n, std::regex(R"(^\s*(\w+))")))
                keys.insert("enum " + m.str(1) + "." + n.str(1));
        }
    });
    each(R"(typedef\s+struct\s+(\w+)\s*\{([^}]*)\})", [&](const std::smatch& m) {
        const std::string s = m.str(1);
        keys.insert("struct " + s);
        std::istringstream body(m.str(2));
        for (std::string decl; std::getline(body, decl, ';');) {
            std::istringstream parts(decl);
            for (std::string part; std::getline(parts, part, ',');) {
                std::smatch n;
                if (std::regex_search(part, n, last_name))
                    keys.insert("field " + s + "." + n.str(1));
            }
        }
    });
    return keys;
}

bool read_file(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    std::stringstream s;
    s << f.rdbuf();
    out = s.str();
    return true;
}

unsigned abi_of(const std::vector<std::string>& lines) {
    for (const std::string& l : lines)
        if (l.rfind("abi ", 0) == 0)
            return static_cast<unsigned>(std::stoul(l.substr(4)));
    return 0;
}

void how_to_change(const char* self, const std::string& golden) {
    std::printf(
        "A layout or signature change of the xshader C ABI needs, in ONE commit:\n"
        "  1. XSH_ABI_VERSION + 1 in libs/shader/include/shader/shader_c.h, with its line in the\n"
        "     version history comment;\n"
        "  2. older callers kept working where possible (append fields, gate them on the caller's\n"
        "     size as XSH_RDNA_OPTIONS_SIZE_12 does), or the reason they cannot in the message;\n"
        "  3. the golden regenerated: %s --dump > %s\n"
        "Then post the commit hash on the consumers' tasks (arch/INTERFACES.md, row \"xsh C ABI\":\n"
        "vulkan / d3d12_xs). If the change was not meant to touch the ABI, revert it instead.\n",
        self, golden.c_str());
}

int check(const char* self, const std::string& golden_path, const std::string& header_path) {
    std::string golden_text, header_text;
    if (!read_file(golden_path, golden_text)) {
        std::printf("FAIL: cannot read the golden snapshot %s\n", golden_path.c_str());
        return 2;
    }
    if (!read_file(header_path, header_text)) {
        std::printf("FAIL: cannot read the header %s\n", header_path.c_str());
        return 2;
    }
    std::vector<std::string> golden;
    {
        std::istringstream s(golden_text);
        for (std::string l; std::getline(s, l);)
            if (!l.empty() && l[0] != '#')
                golden.push_back(l);
    }
    const std::vector<std::string> now = snapshot();
    int rc = 0;

    // Declarations of the header that snapshot() does not list.
    std::set<std::string> listed;
    for (const std::string& l : now)
        listed.insert(key(l));
    std::vector<std::string> uncovered;
    for (const std::string& k : header_keys(header_text))
        if (!listed.count(k))
            uncovered.push_back(k);
    if (!uncovered.empty()) {
        std::printf("FAIL: %s declares what the ABI snapshot does not cover:\n", header_path.c_str());
        for (const std::string& k : uncovered)
            std::printf("  %s\n", k.c_str());
        std::printf("List it in snapshot() of tests/contract/xsh_abi/xsh_abi_snapshot.cpp, then:\n");
        how_to_change(self, golden_path);
        rc = 1;
    }

    if (now == golden) {
        if (rc == 0)
            std::printf("xsh C ABI %u matches %s (%zu lines)\n", XSH_ABI_VERSION,
                        golden_path.c_str(), now.size());
        return rc;
    }
    const unsigned was = abi_of(golden), is = XSH_ABI_VERSION;
    if (is == was)
        std::printf("FAIL: the xshader C ABI changed but XSH_ABI_VERSION is still %u (golden %s).\n",
                    is, golden_path.c_str());
    else if (is < was)
        std::printf("FAIL: XSH_ABI_VERSION went backwards: %u, the golden snapshot is ABI %u.\n", is,
                    was);
    else
        std::printf("FAIL: XSH_ABI_VERSION is %u but the golden snapshot is ABI %u: the snapshot is "
                    "regenerated in the same commit as the bump.\n",
                    is, was);
    const std::set<std::string> g(golden.begin(), golden.end()), n(now.begin(), now.end());
    for (const std::string& l : golden)
        if (!n.count(l))
            std::printf("  - %s    (golden)\n", l.c_str());
    for (const std::string& l : now)
        if (!g.count(l))
            std::printf("  + %s    (this build)\n", l.c_str());
    if (g == n)
        std::printf("  (same lines in another order)\n");
    how_to_change(self, golden_path);
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "--dump" && argc == 2) {
        std::printf("# xshader C ABI snapshot (libs/shader/include/shader/shader_c.h), generated by\n"
                    "# xsh_abi_snapshot --dump; checked by ctest xsh_abi_snapshot. Do not edit by "
                    "hand.\n");
        for (const std::string& l : snapshot())
            std::printf("%s\n", l.c_str());
        return 0;
    }
    if (mode == "--check" && (argc == 3 || (argc == 5 && std::string(argv[3]) == "--header")))
        return check(argv[0], argv[2], argc == 5 ? argv[4] : XSH_ABI_HEADER);
    std::fprintf(stderr, "usage: %s --dump | --check GOLDEN [--header shader_c.h]\n", argv[0]);
    return 2;
}
