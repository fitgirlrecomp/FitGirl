// RDNA2 -> SPIR-V compute translator (translate.hpp). SPIR-V 1.5, GLSL450 memory model with
// PhysicalStorageBuffer64 addressing. Semantics from AMD's RDNA2 ISA guide, implemented here
// independently of the CPU interpreter (interp.cpp), against which tests compare GPU results.
#include "translate.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>

namespace shader::rdna {
namespace {

// ---- SPIR-V opcodes and enums used --------------------------------------------------------
enum : uint16_t {
    OpName = 5,
    OpExtension = 10,
    OpExtInstImport = 11,
    OpExtInst = 12,
    OpMemoryModel = 14,
    OpEntryPoint = 15,
    OpExecutionMode = 16,
    OpCapability = 17,
    OpTypeVoid = 19,
    OpTypeBool = 20,
    OpTypeInt = 21,
    OpTypeFloat = 22,
    OpTypeVector = 23,
    OpTypeArray = 28,
    OpTypeStruct = 30,
    OpTypePointer = 32,
    OpTypeFunction = 33,
    OpConstantTrue = 41,
    OpConstantFalse = 42,
    OpConstant = 43,
    OpFunction = 54,
    OpFunctionEnd = 56,
    OpVariable = 59,
    OpLoad = 61,
    OpStore = 62,
    OpAccessChain = 65,
    OpDecorate = 71,
    OpMemberDecorate = 72,
    OpCompositeExtract = 81,
    OpConvertFToU = 109,
    OpConvertFToS = 110,
    OpConvertSToF = 111,
    OpConvertUToF = 112,
    OpUConvert = 113,
    OpConvertUToPtr = 120,
    OpBitcast = 124,
    OpIAdd = 128,
    OpFNegate = 127,
    OpFAdd = 129,
    OpISub = 130,
    OpFSub = 131,
    OpFDiv = 136,
    OpIMul = 132,
    OpFMul = 133,
    OpIsNan = 156,
    OpLogicalOr = 166,
    OpLogicalAnd = 167,
    OpLogicalNot = 168,
    OpSelect = 169,
    OpIEqual = 170,
    OpINotEqual = 171,
    OpUGreaterThan = 172,
    OpSGreaterThan = 173,
    OpUGreaterThanEqual = 174,
    OpSGreaterThanEqual = 175,
    OpULessThan = 176,
    OpSLessThan = 177,
    OpULessThanEqual = 178,
    OpSLessThanEqual = 179,
    OpFOrdEqual = 180,
    OpFOrdNotEqual = 182,
    OpFOrdLessThan = 184,
    OpFOrdGreaterThan = 186,
    OpFOrdLessThanEqual = 188,
    OpFOrdGreaterThanEqual = 190,
    OpShiftRightLogical = 194,
    OpShiftRightArithmetic = 195,
    OpShiftLeftLogical = 196,
    OpBitwiseOr = 197,
    OpBitwiseXor = 198,
    OpBitwiseAnd = 199,
    OpNot = 200,
    OpLoopMerge = 246,
    OpSelectionMerge = 247,
    OpLabel = 248,
    OpBranch = 249,
    OpBranchConditional = 250,
    OpSwitch = 251,
    OpReturn = 253,
    OpGroupNonUniformBallot = 339,
    OpGroupNonUniformShuffle = 345,
    OpGroupNonUniformQuadBroadcast = 365,
    OpGroupNonUniformQuadSwap = 366,
};
enum : uint32_t {
    kSCInput = 1,
    kSCPushConstant = 9,
    kSCFunction = 7,
    kSCPsb = 5349,
    kScopeSubgroup = 3,
    kBuiltIn = 11,
    kBlock = 2,
    kOffset = 35,
    kArrayStride = 6,
    kAligned = 2,
    kGlslFMin = 79 /* NMin */,
    kGlslFMax = 80 /* NMax */,
    kGlslFma = 50,
    kGlslFClamp = 43,
    kGlslFindLsb = 73,
};
constexpr uint32_t kDone = 0xffffffffu; // pc after s_endpgm

void put(std::vector<uint32_t>& s, uint16_t opcode, std::initializer_list<uint32_t> ops) {
    s.push_back((static_cast<uint32_t>(ops.size() + 1) << 16) | opcode);
    s.insert(s.end(), ops.begin(), ops.end());
}
std::vector<uint32_t> str(std::string_view t) {
    std::vector<uint32_t> w((t.size() + 4) / 4, 0);
    std::memcpy(w.data(), t.data(), t.size());
    return w;
}

class Module {
public:
    uint32_t id() { return next_++; }
    std::vector<uint32_t> head, decorations, globals, entry_vars, body;

    uint32_t t_vec4f = 0, t_vec2f = 0, t_vec3f = 0; // created when used
    uint32_t t_void = 0, t_bool = 0, t_u32 = 0, t_f32 = 0, t_u64 = 0, t_uvec3 = 0, t_uvec4 = 0,
             glsl = 0;
    void init() {
        put_global(OpTypeVoid, t_void = id(), {});
        put_global(OpTypeBool, t_bool = id(), {});
        put_global(OpTypeInt, t_u32 = id(), {32, 0});
        put_global(OpTypeFloat, t_f32 = id(), {32});
        put_global(OpTypeInt, t_u64 = id(), {64, 0});
        put_global(OpTypeVector, t_uvec3 = id(), {t_u32, 3});
        put_global(OpTypeVector, t_uvec4 = id(), {t_u32, 4});
    }
    void put_global(uint16_t opcode, uint32_t result, std::initializer_list<uint32_t> ops) {
        globals.push_back((static_cast<uint32_t>(ops.size() + 2) << 16) | opcode);
        globals.push_back(result);
        globals.insert(globals.end(), ops.begin(), ops.end());
    }
    // OpVariable at module scope: <result type> <result id> <storage class>.
    uint32_t global_var(uint32_t sc, uint32_t type) {
        const uint32_t pt = ptr(sc, type), v = id();
        globals.push_back((4u << 16) | 59 /* OpVariable */);
        globals.insert(globals.end(), {pt, v, sc});
        return v;
    }
    uint32_t ptr(uint32_t sc, uint32_t type) {
        auto& p = ptrs_[{sc, type}];
        if (p == 0) {
            p = id();
            globals.push_back((4u << 16) | OpTypePointer);
            globals.insert(globals.end(), {p, sc, type});
        }
        return p;
    }
    uint32_t u32(uint32_t v) { return constant(t_u32, v); }
    uint32_t u64(uint64_t v) {
        auto& c = consts64_[v];
        if (c == 0) {
            c = id();
            globals.push_back((5u << 16) | OpConstant);
            globals.insert(globals.end(),
                           {t_u64, c, static_cast<uint32_t>(v), static_cast<uint32_t>(v >> 32)});
        }
        return c;
    }
    uint32_t f32(uint32_t bits) { return constant(t_f32, bits); }
    uint32_t boolean(bool v) {
        uint32_t& c = v ? true_ : false_;
        if (c == 0) {
            c = id();
            globals.push_back((3u << 16) | (v ? OpConstantTrue : OpConstantFalse));
            globals.insert(globals.end(), {t_bool, c});
        }
        return c;
    }

private:
    uint32_t constant(uint32_t type, uint32_t v) {
        auto& c = consts_[{type, v}];
        if (c == 0) {
            c = id();
            globals.push_back((4u << 16) | OpConstant);
            globals.insert(globals.end(), {type, c, v});
        }
        return c;
    }
    uint32_t next_ = 1;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> ptrs_, consts_;
    std::map<uint64_t, uint32_t> consts64_;
    uint32_t true_ = 0, false_ = 0;
};

// Compare kind (same encoding idea as the interpreter, independently written): relation, type.
struct Cmp {
    int rel;  // 0 lt 1 eq 2 le 3 gt 4 ne 5 ge; f32 only: 6 ordered, 7 unordered
    int type; // 0 u32 1 i32 2 f32
    bool x;
    bool negated = false; // f32 nlt .. nge: !(ordered relation)
};
bool parse_cmp(std::string_view n, Cmp* c) {
    bool x = false;
    if (n.starts_with("v_cmpx_"))
        x = true, n.remove_prefix(7);
    else if (n.starts_with("v_cmp_"))
        n.remove_prefix(6);
    else
        return false;
    static constexpr std::string_view kRel[] = {"lt", "eq", "le", "gt", "ne", "ge"};
    static constexpr std::string_view kType[] = {"u32", "i32", "f32"};
    static constexpr std::string_view kNeg[] = {"nlt", "neq", "nle", "ngt", "nlg", "nge"};
    for (int r = 0; r < 6; ++r)
        if (n == std::string(kNeg[r]) + "_f32") {
            *c = {r, 2, x, true};
            return true;
        }
    if (n == "o_f32" || n == "u_f32") {
        *c = {n == "o_f32" ? 6 : 7, 2, x, false};
        return true;
    }
    for (int t = 0; t < 3; ++t)
        for (int r = 0; r < 6; ++r) {
            const std::string_view rel = (t == 2 && r == 4) ? std::string_view("lg") : kRel[r];
            if (n.size() == rel.size() + 4 && n.substr(0, rel.size()) == rel &&
                n[rel.size()] == '_' && n.substr(rel.size() + 1) == kType[t]) {
                *c = {r, t, x};
                return true;
            }
        }
    return false;
}

class Translator {
public:
    Translator(std::span<const Inst> p, const ComputeOptions& o)
        : prog_(p), opt_(o), w64_(o.wave_size == 64), stage_(o.stage),
          half_absent_(o.stage != Stage::compute && o.wave_size == 64) {
        io_.stage = o.stage;
        io_.push_words = o.user_sgprs ? o.push_offset + o.user_sgprs : 0;
    }

    std::expected<std::vector<uint32_t>, std::string> run() {
        m_.init();
        // Blocks: leaders at 0, branch targets and after branches / s_endpgm.
        std::set<size_t> leaders{0};
        for (size_t i = 0; i < prog_.size(); ++i)
            index_[prog_[i].offset] = i;
        for (size_t i = 0; i < prog_.size(); ++i) {
            const Inst& in = prog_[i];
            if (in.format != Format::sopp || in.name == nullptr)
                continue;
            const std::string_view n = in.name;
            if (n == "s_branch" || n.starts_with("s_cbranch_")) {
                const int64_t t = int64_t{in.offset} + 4 + int64_t{in.simm16} * 4;
                const auto it = index_.find(static_cast<uint32_t>(t));
                if (it == index_.end())
                    return std::unexpected("branch target is not an instruction at offset " +
                                           std::to_string(in.offset));
                leaders.insert(it->second);
                leaders.insert(i + 1);
            } else if (n == "s_endpgm") {
                leaders.insert(i + 1);
            }
        }
        for (size_t l : leaders)
            if (l < prog_.size())
                block_of_[l] = static_cast<uint32_t>(block_start_.size()),
                block_start_.push_back(l);

        // Interface: builtins and push constants.
        if (stage_ == Stage::compute) {
            local_id_ = builtin_input(m_.t_uvec3, 27);
            local_index_ = builtin_input(m_.t_u32, 29); // LocalInvocationIndex
            group_id_ = builtin_input(m_.t_uvec3, 26);
        } else if (stage_ == Stage::vertex) {
            vertex_index_ = builtin_input(m_.t_u32, 42); // VertexIndex
        } else {
            helper_ = builtin_input(m_.t_bool, 23); // HelperInvocation
        }
        lane_var_ = builtin_input(m_.t_u32, 41);
        if (stage_ == Stage::fragment) // integer fragment inputs, built-ins included
                                       // (VUID-StandaloneSpirv-Flat-04744)
            put(m_.decorations, OpDecorate, {lane_var_, 14 /* Flat */});
        if (stage_ == Stage::fragment) {
            auto r = check_interpolation();
            if (!r)
                return std::unexpected(r.error());
        }
        if (opt_.user_sgprs > 0) {
            const uint32_t arr = m_.id();
            m_.put_global(OpTypeArray, arr, {m_.t_u32, m_.u32(opt_.push_offset + opt_.user_sgprs)});
            put(m_.decorations, OpDecorate, {arr, kArrayStride, 4});
            const uint32_t st = m_.id();
            m_.put_global(OpTypeStruct, st, {arr});
            put(m_.decorations, OpDecorate, {st, kBlock});
            put(m_.decorations, OpMemberDecorate, {st, 0, kOffset, 0});
            push_ = m_.global_var(kSCPushConstant, st);
            push_type_ = st;
            interface_.push_back(push_);
        }
        pc_ = var(m_.t_u32);
        scc_ = var(m_.t_bool);
        tmp_ = var(m_.t_u32);
        if (stage_ == Stage::fragment)
            kill_ = var(m_.t_bool);

        // Function body after the entry block: loop header, switch, cases.
        const uint32_t header = m_.id(), body = m_.id(), sw_merge = m_.id(), cont = m_.id(),
                       merge = m_.id();
        std::vector<uint32_t> case_labels(block_start_.size());
        for (auto& l : case_labels)
            l = m_.id();
        label(header);
        put(cur(), OpLoopMerge, {merge, cont, 0});
        put(cur(), OpBranch, {body});
        label(body);
        const uint32_t pc = load(m_.t_u32, pc_);
        put(cur(), OpSelectionMerge, {sw_merge, 0});
        {
            std::vector<uint32_t> sw{pc, sw_merge};
            for (size_t b = 0; b < block_start_.size(); ++b)
                sw.push_back(static_cast<uint32_t>(b)), sw.push_back(case_labels[b]);
            cur().push_back((static_cast<uint32_t>(sw.size() + 1) << 16) | OpSwitch);
            cur().insert(cur().end(), sw.begin(), sw.end());
        }
        for (size_t b = 0; b < block_start_.size(); ++b) {
            label(case_labels[b]);
            const size_t end = b + 1 < block_start_.size() ? block_start_[b + 1] : prog_.size();
            uint32_t next_pc =
                b + 1 < block_start_.size() ? m_.u32(static_cast<uint32_t>(b + 1)) : m_.u32(kDone);
            for (size_t i = block_start_[b]; i < end; ++i) {
                in_ = &prog_[i];
                auto r = emit(prog_[i], b, &next_pc);
                if (!r || !err_.empty())
                    return std::unexpected((r ? err_ : r.error()) + " (" +
                                           (prog_[i].name ? prog_[i].name : "?") + ") at offset " +
                                           std::to_string(prog_[i].offset));
            }
            store(pc_, next_pc);
            put(cur(), OpBranch, {sw_merge});
        }
        label(sw_merge);
        put(cur(), OpBranch, {cont});
        label(cont);
        const uint32_t pc2 = load(m_.t_u32, pc_);
        const uint32_t done = op2(m_.t_bool, OpIEqual, pc2, m_.u32(kDone));
        put(cur(), OpBranchConditional, {done, merge, header});
        label(merge);
        put(cur(), OpReturn, {});

        return assemble(header);
    }

private:
    // ---- helpers --------------------------------------------------------------------------
    std::vector<uint32_t>& cur() { return m_.body; }
    void label(uint32_t l) { put(cur(), OpLabel, {l}); }
    uint32_t builtin_input(uint32_t type, uint32_t builtin) {
        const uint32_t v = m_.global_var(kSCInput, type);
        put(m_.decorations, OpDecorate, {v, kBuiltIn, builtin});
        interface_.push_back(v);
        return v;
    }
    uint32_t var(uint32_t type) {
        const uint32_t v = m_.id();
        put(m_.entry_vars, OpVariable, {m_.ptr(kSCFunction, type), v, kSCFunction});
        return v;
    }
    uint32_t load(uint32_t type, uint32_t ptr) {
        const uint32_t r = m_.id();
        put(cur(), OpLoad, {type, r, ptr});
        return r;
    }
    void store(uint32_t ptr, uint32_t value) { put(cur(), OpStore, {ptr, value}); }
    uint32_t op1(uint32_t type, uint16_t opcode, uint32_t a) {
        const uint32_t r = m_.id();
        put(cur(), opcode, {type, r, a});
        return r;
    }
    uint32_t op2(uint32_t type, uint16_t opcode, uint32_t a, uint32_t b) {
        const uint32_t r = m_.id();
        put(cur(), opcode, {type, r, a, b});
        return r;
    }
    uint32_t select(uint32_t type, uint32_t c, uint32_t a, uint32_t b) {
        const uint32_t r = m_.id();
        put(cur(), OpSelect, {type, r, c, a, b});
        return r;
    }
    uint32_t glsl(uint32_t type, uint32_t inst, std::initializer_list<uint32_t> args) {
        if (m_.glsl == 0)
            m_.glsl = m_.id();
        const uint32_t r = m_.id();
        std::vector<uint32_t> ops{type, r, m_.glsl, inst};
        ops.insert(ops.end(), args.begin(), args.end());
        cur().push_back((static_cast<uint32_t>(ops.size() + 1) << 16) | OpExtInst);
        cur().insert(cur().end(), ops.begin(), ops.end());
        return r;
    }
    uint32_t as_f(uint32_t u) { return op1(m_.t_f32, OpBitcast, u); }
    // f32 -> f16 bits rounded toward zero, in integer arithmetic (SPIR-V's FPRoundingMode is
    // only allowed on conversions stored to 16-bit memory): truncated mantissa, denormal results
    // shifted, overflow to the largest finite f16, NaN quiet, infinities kept.
    uint32_t f16_rtz(uint32_t f) {
        const uint32_t T = m_.t_u32, B = m_.t_bool;
        const uint32_t x = as_u(f);
        auto c = [&](uint32_t v) {
            return m_.u32(v);
        };
        const uint32_t sign =
            op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, x, c(16)), c(0x8000));
        const uint32_t e = op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, x, c(23)), c(0xff));
        const uint32_t man = op2(T, OpBitwiseAnd, x, c(0x7fffff));
        const uint32_t normal =
            op2(T, OpBitwiseOr, op2(T, OpShiftLeftLogical, op2(T, OpISub, e, c(112)), c(10)),
                op2(T, OpShiftRightLogical, man, c(13)));
        // e in 103..112: f16 denormal = (man | 1 << 23) >> (126 - e)
        const uint32_t denorm = op2(T, OpShiftRightLogical, op2(T, OpBitwiseOr, man, c(0x800000)),
                                    op2(T, OpISub, c(126), e));
        uint32_t r = select(T, op2(B, OpUGreaterThanEqual, e, c(113)), normal, denorm);
        r = select(T, op2(B, OpULessThan, e, c(103)), c(0), r);
        r = select(T, op2(B, OpUGreaterThanEqual, e, c(143)), c(0x7bff), r); // overflow
        const uint32_t special = select(T, op2(B, OpINotEqual, man, c(0)), c(0x7e00), c(0x7c00));
        r = select(T, op2(B, OpIEqual, e, c(255)), special, r);
        return op2(T, OpBitwiseOr, sign, r);
    }
    // f32 -> f16 bits, round to nearest even, in integer arithmetic (as f16_rtz): the rounding
    // increment is applied to the truncated code, so a carry out of the mantissa raises the
    // exponent, and values from 65520 up become infinity.
    uint32_t f16_rne(uint32_t f) {
        const uint32_t T = m_.t_u32, B = m_.t_bool;
        const uint32_t x = as_u(f);
        auto c = [&](uint32_t v) {
            return m_.u32(v);
        };
        const uint32_t sign =
            op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, x, c(16)), c(0x8000));
        const uint32_t e = op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, x, c(23)), c(0xff));
        const uint32_t man = op2(T, OpBitwiseAnd, x, c(0x7fffff));
        // normal range (e >= 113): code = ((e - 112) << 10) | (man >> 13); drop = man & 0x1fff
        const uint32_t ncode =
            op2(T, OpBitwiseOr, op2(T, OpShiftLeftLogical, op2(T, OpISub, e, c(112)), c(10)),
                op2(T, OpShiftRightLogical, man, c(13)));
        const uint32_t ndrop = op2(T, OpBitwiseAnd, man, c(0x1fff));
        const uint32_t nup = op2(
            B, OpLogicalOr, op2(B, OpUGreaterThan, ndrop, c(0x1000)),
            op2(B, OpLogicalAnd, op2(B, OpIEqual, ndrop, c(0x1000)),
                op2(B, OpINotEqual, op2(T, OpBitwiseAnd, ncode, c(1)), c(0))));
        const uint32_t normal = op2(T, OpIAdd, ncode, select(T, nup, c(1), c(0)));
        // denormal range (103 <= e <= 112): full = man | 1 << 23, shift = 126 - e (14..23)
        const uint32_t full = op2(T, OpBitwiseOr, man, c(0x800000));
        const uint32_t shift = op2(T, OpISub, c(126), e);
        const uint32_t dcode = op2(T, OpShiftRightLogical, full, shift);
        const uint32_t one = c(1);
        const uint32_t dmask = op2(T, OpISub, op2(T, OpShiftLeftLogical, one, shift), one);
        const uint32_t drem = op2(T, OpBitwiseAnd, full, dmask);
        const uint32_t dhalf =
            op2(T, OpShiftLeftLogical, one, op2(T, OpISub, shift, one));
        const uint32_t dup = op2(
            B, OpLogicalOr, op2(B, OpUGreaterThan, drem, dhalf),
            op2(B, OpLogicalAnd, op2(B, OpIEqual, drem, dhalf),
                op2(B, OpINotEqual, op2(T, OpBitwiseAnd, dcode, c(1)), c(0))));
        const uint32_t denorm = op2(T, OpIAdd, dcode, select(T, dup, c(1), c(0)));
        uint32_t r = select(T, op2(B, OpUGreaterThanEqual, e, c(113)), normal, denorm);
        // e == 102: 2^-25 <= |x| < 2^-24 rounds to the smallest denormal unless exactly 2^-25
        r = select(T, op2(B, OpIEqual, e, c(102)),
                   select(T, op2(B, OpINotEqual, man, c(0)), c(1), c(0)), r);
        r = select(T, op2(B, OpULessThan, e, c(102)), c(0), r);
        r = select(T, op2(B, OpUGreaterThanEqual, e, c(143)), c(0x7c00), r); // overflow: infinity
        const uint32_t special = select(T, op2(B, OpINotEqual, man, c(0)), c(0x7e00), c(0x7c00));
        r = select(T, op2(B, OpIEqual, e, c(255)), special, r);
        // a rounded-up normal code can reach 0x7c00 (infinity) by itself: correct for e = 142
        return op2(T, OpBitwiseOr, sign, r);
    }
    uint32_t as_u(uint32_t f) { return op1(m_.t_u32, OpBitcast, f); }

    uint32_t sgpr(uint16_t code) { // variable of a scalar register (0..127)
        auto& v = s_[code];
        if (v == 0)
            v = var(m_.t_u32);
        return v;
    }
    uint32_t vgpr(uint16_t n) { // of the current half in wave64
        auto& v = v_[static_cast<uint16_t>(n * 2 + half_)];
        if (v == 0)
            v = var(m_.t_u32);
        return v;
    }

    // Value of a scalar operand; an unsupported one records the first error (err_) and gives 0.
    uint32_t sread(uint16_t code) {
        if (code < 128)
            return load(m_.t_u32, sgpr(code));
        if (code == op::kZero)
            return m_.u32(0);
        if (code >= 129 && code <= 192)
            return m_.u32(code - 128u);
        if (code >= 193 && code <= 208)
            return m_.u32(static_cast<uint32_t>(192 - static_cast<int>(code)));
        static constexpr uint32_t kFloats[9] = {0x3f000000, 0xbf000000, 0x3f800000,
                                                0xbf800000, 0x40000000, 0xc0000000,
                                                0x40800000, 0xc0800000, 0x3e22f983};
        if (code >= 240 && code <= 248)
            return m_.u32(kFloats[code - 240]);
        if (code == op::kLiteral)
            return m_.u32(in_->literal);
        if (code == op::kScc)
            return select(m_.t_u32, load(m_.t_bool, scc_), m_.u32(1), m_.u32(0));
        if (code == op::kVccz || code == op::kExecz)
            return select(m_.t_u32, mask_zero(code == op::kVccz ? op::kVccLo : op::kExecLo),
                          m_.u32(1), m_.u32(0));
        if (err_.empty())
            err_ = "unsupported scalar operand " + std::to_string(code);
        return m_.u32(0);
    }
    uint32_t vread(uint16_t code) {
        if (code >= op::kVgpr)
            return load(m_.t_u32, vgpr(static_cast<uint16_t>(code - op::kVgpr)));
        if (code == op::kDpp16 && in_ != nullptr && in_->dpp && dpp_src0_ != 0)
            return dpp_src0_;
        return sread(code);
    }
    // DPP16 operand 0 of the current half (decode.hpp dpp_refusal: the subset). Lanes are the
    // subgroup's invocations (wave64: the half's), so a quad of four lanes is a SPIR-V quad
    // (SubgroupLocalInvocationId / 4; fragment: the 2x2 pixel quad, as the hardware's) and a row
    // of 16 lanes is invocations 16r .. 16r + 15. quad_perm: the lane of quad index i reads quad
    // index sel_i, i.e. its own value after a quad swap by sel_i ^ i (0 none, 1 horizontal,
    // 2 vertical, 3 diagonal), or a quad broadcast when every sel_i is equal. row_mirror /
    // row_half_mirror: a shuffle from lane ^ 15 / lane ^ 7. FI is set (dpp_refusal), so inactive
    // lanes are read too: every invocation holds its lanes' VGPRs, active or not. HYPOTHESIS for
    // fragment stages: helper invocations take part in the shuffle of the row forms (Vulkan
    // guarantees it for quad operations only).
    uint32_t dpp_operand(const Inst& in) {
        const uint32_t T = m_.t_u32, B = m_.t_bool;
        const uint32_t x = load(T, vgpr(in.dpp_vgpr));
        const uint32_t scope = m_.u32(kScopeSubgroup);
        if (in.dpp_ctrl == 0x140 || in.dpp_ctrl == 0x141) {
            const uint32_t from =
                op2(T, OpBitwiseXor, lane(), m_.u32(in.dpp_ctrl == 0x140 ? 15 : 7));
            const uint32_t r = m_.id();
            put(cur(), OpGroupNonUniformShuffle, {T, r, scope, x, from});
            return r;
        }
        quad_ = true;
        unsigned sel[4];
        for (unsigned i = 0; i < 4; ++i)
            sel[i] = (in.dpp_ctrl >> (2 * i)) & 3;
        if (sel[0] == sel[1] && sel[1] == sel[2] && sel[2] == sel[3]) {
            const uint32_t r = m_.id();
            put(cur(), OpGroupNonUniformQuadBroadcast, {T, r, scope, x, m_.u32(sel[0])});
            return r;
        }
        uint32_t value[4] = {x, 0, 0, 0}; // by sel_i ^ i
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned d = sel[i] ^ i;
            if (value[d] == 0) {
                value[d] = m_.id();
                put(cur(), OpGroupNonUniformQuadSwap, {T, value[d], scope, x, m_.u32(d - 1)});
            }
        }
        const uint32_t q = op2(T, OpBitwiseAnd, lane(), m_.u32(3));
        uint32_t r = value[sel[3] ^ 3];
        for (unsigned i = 3; i-- > 0;)
            if (value[sel[i] ^ i] != r)
                r = select(T, op2(B, OpIEqual, q, m_.u32(i)), value[sel[i] ^ i], r);
        return r;
    }
    void swrite(uint16_t code, uint32_t value) {
        if (code != op::kNull && code < 128)
            store(sgpr(code), value);
    }
    uint32_t lane() { return load(m_.t_u32, lane_var_); }
    uint32_t bit_of(uint32_t mask, uint32_t lane_id) { // (mask >> lane) & 1 != 0
        const uint32_t sh = op2(m_.t_u32, OpShiftRightLogical, mask, lane_id);
        return op2(m_.t_bool, OpINotEqual, op2(m_.t_u32, OpBitwiseAnd, sh, m_.u32(1)), m_.u32(0));
    }
    // The SGPR holding the current half of a lane mask at `code` (wave64: pairs).
    uint16_t mask_half(uint16_t code) const {
        return w64_ && code < 127 ? static_cast<uint16_t>(code + half_) : code;
    }
    uint32_t mask_read(uint16_t code) { // the current half of a lane mask operand
        return code < 128 ? load(m_.t_u32, sgpr(mask_half(code))) : sread(code);
    }
    uint32_t mask_zero(uint16_t code) { // the whole mask at `code` is zero
        uint32_t z = op2(m_.t_bool, OpIEqual, load(m_.t_u32, sgpr(code)), m_.u32(0));
        if (w64_)
            z = op2(m_.t_bool, OpLogicalAnd, z,
                    op2(m_.t_bool, OpIEqual, load(m_.t_u32, sgpr(static_cast<uint16_t>(code + 1))),
                        m_.u32(0)));
        return z;
    }
    // 64-bit scalar operand as {lo, hi}: SGPR pair, sign-extended integer constant, literal.
    std::pair<uint32_t, uint32_t> sread64(uint16_t code) {
        if (code < 127)
            return {load(m_.t_u32, sgpr(code)),
                    load(m_.t_u32, sgpr(static_cast<uint16_t>(code + 1)))};
        if (code >= 240 && code <= 248 && err_.empty())
            err_ = "64-bit float inline constant";
        const bool neg = code >= 193 && code <= 208;
        return {sread(code), m_.u32(neg ? 0xffffffffu : 0)};
    }
    uint32_t exec_bit() { return bit_of(load(m_.t_u32, sgpr(mask_half(op::kExecLo))), lane()); }
    // A lane mask produced for the current half; with the upper half absent, the upper SGPR of
    // the pair is written 0 (no lane there).
    void mask_write(uint16_t code, uint32_t value) {
        swrite(mask_half(code), value);
        if (half_absent_ && code < 127)
            swrite(static_cast<uint16_t>(code + 1), m_.u32(0));
    }
    std::expected<void, std::string> emit_export(const Inst& in);
    std::expected<void, std::string> emit_buffer(const Inst& in, std::string_view n);
    std::expected<void, std::string> emit_buffer_format(const Inst& in, std::string_view n);
    struct BufferAccess {
        uint32_t at, out, d3; // u64 address, bool out of range, V# dword 3
    };
    BufferAccess buffer_access(const Inst& in, uint32_t payload);
    uint32_t buf_table_ = 0; // format id -> packed {channels, bits, nfmt, valid} (emit_buffer_format)
    std::expected<void, std::string> emit_interp(const Inst& in, size_t index);
    std::expected<void, std::string> check_interpolation();
    uint32_t stage_var(uint32_t sc, uint32_t type, uint32_t location,
                       bool flat) { // Input / Output with Location
        const uint32_t v = m_.global_var(sc, type);
        put(m_.decorations, OpDecorate, {v, 30 /* Location */, location});
        if (flat)
            put(m_.decorations, OpDecorate, {v, 14 /* Flat */});
        interface_.push_back(v);
        return v;
    }
    uint32_t ballot(uint32_t pred) {
        const uint32_t r = m_.id();
        put(cur(), OpGroupNonUniformBallot, {m_.t_uvec4, r, m_.u32(kScopeSubgroup), pred});
        const uint32_t x = m_.id();
        put(cur(), OpCompositeExtract, {m_.t_u32, x, r, 0});
        return x;
    }
    void vwrite(uint16_t vdst, uint32_t value, uint32_t active) { // predicated VGPR write
        const uint32_t v = vgpr(vdst);
        store(v, select(m_.t_u32, active, value, load(m_.t_u32, v)));
    }
    // Structured if (cond) { f(); }
    template <class F>
    void if_then(uint32_t cond, F f) {
        const uint32_t t = m_.id(), merge = m_.id();
        put(cur(), OpSelectionMerge, {merge, 0});
        put(cur(), OpBranchConditional, {cond, t, merge});
        label(t);
        f();
        put(cur(), OpBranch, {merge});
        label(merge);
    }
    uint32_t addr64(uint32_t lo, uint32_t hi) {
        const uint32_t l = op1(m_.t_u64, OpUConvert, lo), h = op1(m_.t_u64, OpUConvert, hi);
        return op2(m_.t_u64, OpBitwiseOr, l, op2(m_.t_u64, OpShiftLeftLogical, h, m_.u64(32)));
    }
    // Guest GPU virtual address -> device address through the d3d12_xs page table (rt::VaTable:
    // level 1 = 1024 entries of 1 GiB, level 2 = 16384 entries of 64 KiB, both of 8 bytes; an
    // entry is the device address of the next level / of the guest page; unmapped pages point at
    // a zeroed dummy page). The table's device address is a 64-bit specialization constant
    // (opt_.va_table_spec_id; the dxil-spirv patch uses the same). Addresses at or above 2^40
    // are mapped through address 0 (unmapped: the dummy page), never wrapped into the table.
    // Each access is translated alone, so an access never spans two pages. Identity when
    // va_table_spec_id is 0.
    uint32_t va(uint32_t address) {
        if (opt_.va_table_spec_id == 0)
            return address;
        const uint32_t U64 = m_.t_u64, B = m_.t_bool;
        if (va_table_ == 0) {
            va_table_ = m_.id();
            m_.globals.push_back((5u << 16) | 50 /* OpSpecConstant */);
            m_.globals.insert(m_.globals.end(), {U64, va_table_, 0u, 0u});
            put(m_.decorations, OpDecorate, {va_table_, 1 /* SpecId */, opt_.va_table_spec_id});
        }
        auto load64 = [&](uint32_t at) {
            const uint32_t p = op1(m_.ptr(kSCPsb, U64), OpConvertUToPtr, at);
            const uint32_t r = m_.id();
            put(cur(), OpLoad, {U64, r, p, kAligned, 8});
            return r;
        };
        const uint32_t high = op2(B, OpINotEqual, op2(U64, OpShiftRightLogical, address, m_.u64(40)),
                                  m_.u64(0));
        const uint32_t a = select(U64, high, m_.u64(0), address);
        const uint32_t l1i = op2(U64, OpBitwiseAnd, op2(U64, OpShiftRightLogical, a, m_.u64(30)),
                                 m_.u64(0x3ff));
        const uint32_t l2 = load64(op2(U64, OpIAdd, va_table_, op2(U64, OpIMul, l1i, m_.u64(8))));
        const uint32_t l2i = op2(U64, OpBitwiseAnd, op2(U64, OpShiftRightLogical, a, m_.u64(16)),
                                 m_.u64(0x3fff));
        const uint32_t page = load64(op2(U64, OpIAdd, l2, op2(U64, OpIMul, l2i, m_.u64(8))));
        return op2(U64, OpIAdd, page, op2(U64, OpBitwiseAnd, a, m_.u64(0xffff)));
    }
    uint32_t va_table_ = 0;
    uint32_t mem_load(uint32_t address) {
        address = va(address);
        const uint32_t p = op1(m_.ptr(kSCPsb, m_.t_u32), OpConvertUToPtr, address);
        const uint32_t r = m_.id();
        put(cur(), OpLoad, {m_.t_u32, r, p, kAligned, 4});
        return r;
    }
    void mem_store(uint32_t address, uint32_t value) {
        address = va(address);
        const uint32_t p = op1(m_.ptr(kSCPsb, m_.t_u32), OpConvertUToPtr, address);
        put(cur(), OpStore, {p, value, kAligned, 4});
    }
    uint32_t t_u8() { // 8-bit integers in memory (Int8 + StorageBuffer8BitAccess)
        if (u8_ == 0) {
            u8_ = m_.id();
            m_.put_global(OpTypeInt, u8_, {8, 0});
        }
        return u8_;
    }
    uint32_t mem_load8(uint32_t address) {
        address = va(address);
        const uint32_t p = op1(m_.ptr(kSCPsb, t_u8()), OpConvertUToPtr, address);
        const uint32_t r = m_.id();
        put(cur(), OpLoad, {t_u8(), r, p, kAligned, 1});
        return op1(m_.t_u32, OpUConvert, r);
    }
    void mem_store8(uint32_t address, uint32_t value) {
        address = va(address);
        const uint32_t p = op1(m_.ptr(kSCPsb, t_u8()), OpConvertUToPtr, address);
        put(cur(), OpStore, {p, op1(t_u8(), OpUConvert, value), kAligned, 1});
    }
    std::expected<void, std::string> emit_ds(const Inst& in, std::string_view n);
    // Batch-1 scalar instructions: true when `n` was one of them (emitted).
    std::expected<bool, std::string> emit_scalar_ext(const Inst& in, std::string_view n, uint32_t a, uint32_t b);
    uint32_t u64_of(uint32_t lo, uint32_t hi) { return addr64(lo, hi); }
    std::pair<uint32_t, uint32_t> split64(uint32_t v) {
        return {op1(m_.t_u32, OpUConvert, v),
                op1(m_.t_u32, OpUConvert, op2(m_.t_u64, OpShiftRightLogical, v, m_.u64(32)))};
    }
    // Class index of a float (V_CMP_CLASS bit numbers), from its bits.
    uint32_t fp_class(uint32_t bits, unsigned exp_bits, unsigned man_bits) {
        const uint32_t T = m_.t_u32, B = m_.t_bool;
        const uint32_t sign = op2(B, OpINotEqual,
                                  op2(T, OpBitwiseAnd, bits, m_.u32(1u << (exp_bits + man_bits))), m_.u32(0));
        const uint32_t e = op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, bits, m_.u32(man_bits)),
                               m_.u32((1u << exp_bits) - 1));
        const uint32_t m = op2(T, OpBitwiseAnd, bits, m_.u32((1u << man_bits) - 1));
        const uint32_t mzero = op2(B, OpIEqual, m, m_.u32(0));
        auto pick = [&](uint32_t neg, uint32_t pos) { return select(T, sign, m_.u32(neg), m_.u32(pos)); };
        const uint32_t quiet = op2(B, OpINotEqual, op2(T, OpBitwiseAnd, m, m_.u32(1u << (man_bits - 1))), m_.u32(0));
        const uint32_t special = select(T, mzero, pick(2, 9), select(T, quiet, m_.u32(1), m_.u32(0)));
        const uint32_t zero_den = select(T, mzero, pick(5, 6), pick(4, 7));
        return select(T, op2(B, OpIEqual, e, m_.u32((1u << exp_bits) - 1)), special,
                      select(T, op2(B, OpIEqual, e, m_.u32(0)), zero_den, pick(3, 8)));
    }
    // f16 bits (low half) -> f32 bits, exactly (denormals included; NaN payload kept).
    uint32_t f16_to_f32(uint32_t h) {
        const uint32_t T = m_.t_u32, B = m_.t_bool, F = m_.t_f32;
        const uint32_t sign = op2(T, OpShiftLeftLogical, op2(T, OpBitwiseAnd, h, m_.u32(0x8000)), m_.u32(16));
        const uint32_t e = op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, h, m_.u32(10)), m_.u32(31));
        const uint32_t m = op2(T, OpBitwiseAnd, h, m_.u32(0x3ff));
        const uint32_t normal = op2(T, OpBitwiseOr, op2(T, OpShiftLeftLogical, op2(T, OpIAdd, e, m_.u32(112)), m_.u32(23)),
                                    op2(T, OpShiftLeftLogical, m, m_.u32(13)));
        const uint32_t special = op2(T, OpBitwiseOr, m_.u32(0x7f800000), op2(T, OpShiftLeftLogical, m, m_.u32(13)));
        // denormal: m * 2^-24, exact in f32
        const uint32_t den = as_u(op2(F, OpFMul, op1(F, OpConvertUToF, m), m_.f32(0x33800000 /* 2^-24 */)));
        uint32_t r = select(T, op2(B, OpIEqual, e, m_.u32(31)), special, normal);
        r = select(T, op2(B, OpIEqual, e, m_.u32(0)), den, r);
        return op2(T, OpBitwiseOr, sign, r);
    }
    uint32_t lds_ = 0, lds_dwords_ = 0;
    // Pointer to LDS dword `index` (a u32 value).
    uint32_t lds_ptr(uint32_t index) {
        const uint32_t p = m_.id();
        put(cur(), OpAccessChain, {m_.ptr(4 /* Workgroup */, m_.t_u32), p, lds_, index});
        return p;
    }
    void barrier(uint32_t execution_scope) { // with acquire-release of every memory kind used
        put(cur(), 224 /* OpControlBarrier */,
            {m_.u32(execution_scope), m_.u32(execution_scope),
             m_.u32(0x8 /* AcquireRelease */ | 0x40 /* Uniform */ | 0x100 /* Workgroup */ |
                    0x800 /* Image */)});
    }
    // UNORM8 -> f32 exactly (the correctly rounded byte / 255, as the hardware's conversion): a
    // constant table of the 256 values; a division on the GPU may be off by an ulp.
    uint32_t unorm8_table_ = 0;
    uint32_t unorm8(uint32_t byte) {
        const uint32_t F = m_.t_f32;
        if (unorm8_table_ == 0) {
            const uint32_t arr = m_.id();
            m_.put_global(OpTypeArray, arr, {F, m_.u32(256)});
            std::vector<uint32_t> ops{arr, 0};
            for (uint32_t i = 0; i < 256; ++i)
                ops.push_back(m_.f32(std::bit_cast<uint32_t>(static_cast<float>(i) / 255.0f)));
            const uint32_t init = m_.id();
            ops[1] = init;
            m_.globals.push_back((static_cast<uint32_t>(ops.size() + 1) << 16) | 44 /* OpConstantComposite */);
            m_.globals.insert(m_.globals.end(), ops.begin(), ops.end());
            const uint32_t pt = m_.ptr(6 /* Private */, arr); // before the variable's words
            unorm8_table_ = m_.id();
            m_.globals.push_back((5u << 16) | OpVariable);
            m_.globals.insert(m_.globals.end(), {pt, unorm8_table_, 6u, init});
            interface_.push_back(unorm8_table_);
        }
        const uint32_t p = m_.id();
        put(cur(), OpAccessChain, {m_.ptr(6, F), p, unorm8_table_, byte});
        return as_u(load(F, p));
    }
    std::expected<void, std::string> emit_image(const Inst& in, std::string_view n);
    std::expected<void, std::string> emit_sample(const Inst& in, std::string_view n);
    uint32_t t_sampler_ = 0;
    std::map<uint8_t, std::pair<uint32_t, uint32_t>> image_types_; // MIMG dim -> image, sampled image
    uint32_t image_var_[kMaxTextureBindings] = {}, sampler_var_[kMaxTextureBindings] = {};
    uint8_t image_dim_[kMaxTextureBindings] = {};
    uint32_t m31_(uint32_t v) { return op2(m_.t_u32, OpBitwiseAnd, v, m_.u32(31)); }
    uint32_t vop3_fsrc(const Inst& in, unsigned i, uint32_t x) {
        if (in.format != Format::vop3 && !in.sdwa && !in.dpp)
            return x;
        if ((in.abs >> i) & 1)
            x = op2(m_.t_u32, OpBitwiseAnd, x, m_.u32(0x7fffffff));
        if ((in.neg >> i) & 1)
            x = op2(m_.t_u32, OpBitwiseXor, x, m_.u32(0x80000000));
        return x;
    }
    // SDWA operand / destination selection (as the interpreter, interp.cpp sdwa_src / sdwa_dst).
    uint32_t sdwa_src(const Inst& in, unsigned i, uint32_t x) {
        if (!in.sdwa || in.sdwa_sel[i] >= 6)
            return x;
        const uint32_t T = m_.t_u32;
        const unsigned sel = in.sdwa_sel[i];
        const unsigned bits = sel < 4 ? 8 : 16, shift = sel < 4 ? 8 * sel : 16 * (sel - 4);
        // extract with a left shift then a logical / arithmetic right shift
        const uint32_t up = op2(T, OpShiftLeftLogical, x, m_.u32(32 - bits - shift));
        return op2(T, in.sdwa_sext[i] ? OpShiftRightArithmetic : OpShiftRightLogical, up,
                   m_.u32(32 - bits));
    }
    uint32_t sdwa_dst(const Inst& in, uint32_t old, uint32_t r) {
        const uint32_t T = m_.t_u32, B = m_.t_bool;
        const unsigned bits = in.dst_sel < 4 ? 8 : 16,
                       shift = in.dst_sel < 4 ? 8 * in.dst_sel : 16 * (in.dst_sel - 4);
        const uint32_t field = ((1u << bits) - 1) << shift;
        const uint32_t v = op2(T, OpBitwiseAnd, op2(T, OpShiftLeftLogical, r, m_.u32(shift)), m_.u32(field));
        if (in.dst_unused == 2)
            return op2(T, OpBitwiseOr, op2(T, OpBitwiseAnd, old, m_.u32(~field)), v);
        if (in.dst_unused == 1) {
            const uint32_t negative = op2(B, OpINotEqual,
                                          op2(T, OpBitwiseAnd, r, m_.u32(1u << (bits - 1))), m_.u32(0));
            const uint32_t above = shift + bits >= 32 ? 0u : ~0u << (shift + bits);
            return select(T, negative, op2(T, OpBitwiseOr, v, m_.u32(above)), v);
        }
        return v;
    }
    // AMD transcendental and fract results with their special values made explicit (Vulkan leaves
    // log2 of x <= 0, division by 0 and the like undefined). Precision is the device's: these are
    // approximate, unlike the rest of the VALU.
    uint32_t transcendental(std::string_view n, uint32_t x) {
        const uint32_t F = m_.t_f32, B = m_.t_bool, T = m_.t_u32;
        auto c = [&](uint32_t bits) { return m_.f32(bits); };
        const uint32_t ax = glsl(F, 4 /* FAbs */, {x});
        const uint32_t is_nan = op1(B, 156 /* OpIsNan */, x);
        const uint32_t is_inf = op2(B, OpFOrdEqual, ax, c(0x7f800000));
        const uint32_t is_zero = op2(B, OpFOrdEqual, ax, c(0));
        const uint32_t sign = op2(T, OpBitwiseAnd, as_u(x), m_.u32(0x80000000));
        auto with_sign = [&](uint32_t magnitude_bits) {
            return as_f(op2(T, OpBitwiseOr, sign, m_.u32(magnitude_bits)));
        };
        const uint32_t qnan = c(0x7fc00000);
        uint32_t r;
        if (n == "v_rcp_f32") {
            // Vulkan's division is accurate for |y| in [2^-126, 2^126]: scale larger values.
            const uint32_t big = op2(B, OpFOrdGreaterThan, ax, c(0x7e800000)); // 2^126
            const uint32_t num = select(F, big, c(0x3e800000), c(0x3f800000)); // 0.25, 1
            const uint32_t den = select(F, big, op2(F, OpFMul, x, c(0x3e800000)), x);
            r = op2(F, OpFDiv, num, den);
            r = select(F, is_inf, with_sign(0), r);
            r = select(F, is_zero, with_sign(0x7f800000), r);
        } else if (n == "v_sqrt_f32") {
            r = glsl(F, 31 /* Sqrt */, {x});
            r = select(F, op2(B, OpFOrdLessThan, x, c(0)), qnan, r);
            r = select(F, op2(B, OpFOrdEqual, x, c(0x7f800000)), x, r);
            r = select(F, is_zero, x, r); // keeps -0
        } else if (n == "v_rsq_f32") {
            r = glsl(F, 32 /* InverseSqrt */, {x});
            r = select(F, op2(B, OpFOrdLessThan, x, c(0)), qnan, r);
            r = select(F, op2(B, OpFOrdEqual, x, c(0x7f800000)), c(0), r);
            r = select(F, is_zero, with_sign(0x7f800000), r); // 1 / sqrt(-0) = -inf
        } else if (n == "v_exp_f32") {
            r = glsl(F, 29 /* Exp2 */, {x});
            r = select(F, op2(B, OpFOrdGreaterThanEqual, x, c(0x43000000)), c(0x7f800000), r); // 128
            r = select(F, op2(B, OpFOrdEqual, x, c(0xff800000)), c(0), r);
        } else if (n == "v_log_f32") {
            r = glsl(F, 30 /* Log2 */, {x});
            r = select(F, op2(B, OpFOrdLessThan, x, c(0)), qnan, r);
            r = select(F, op2(B, OpFOrdEqual, x, c(0x7f800000)), x, r);
            r = select(F, is_zero, c(0xff800000), r);
        } else if (n == "v_fract_f32") {
            r = glsl(F, kGlslFMin, {op2(F, OpFSub, x, glsl(F, 8 /* Floor */, {x})), c(0x3f7fffff)});
            r = select(F, is_inf, qnan, r);
        } else { // v_sin_f32 / v_cos_f32: the argument is in revolutions
            const uint32_t t = op2(F, OpFSub, x, glsl(F, 2 /* RoundEven */, {x})); // [-0.5, 0.5]
            const uint32_t a = op2(F, OpFMul, t, c(0x40c90fdb)); // 2 pi
            r = glsl(F, n == "v_sin_f32" ? 13 /* Sin */ : 14 /* Cos */, {a});
            r = select(F, is_inf, qnan, r);
        }
        return select(F, is_nan, qnan, r);
    }
    uint32_t vop3_fdst(const Inst& in, uint32_t fx) { // float result -> float result
        if (in.format != Format::vop3 && !in.sdwa)
            return fx;
        static constexpr uint32_t kMul[4] = {0, 0x40000000, 0x40800000, 0x3f000000};
        if (in.omod != 0)
            fx = op2(m_.t_f32, OpFMul, fx, m_.f32(kMul[in.omod]));
        if (in.clamp)
            fx = glsl(m_.t_f32, kGlslFClamp, {fx, m_.f32(0), m_.f32(0x3f800000)});
        return fx;
    }

    // ---- instructions ---------------------------------------------------------------------
    std::expected<void, std::string> emit(const Inst& in, size_t block, uint32_t* next_pc);
    std::expected<void, std::string> emit_valu(const Inst& in, std::string_view n);
    std::expected<void, std::string> emit_fma_mix(const Inst& in, std::string_view n, uint16_t vd,
                                                  std::array<uint32_t, 3> raw);
    std::expected<void, std::string> emit_lanes(const Inst& in, std::string_view n);

    std::vector<uint32_t> assemble(uint32_t loop_header) {
        // Initial state first: it may create variables, types and constants.
        std::vector<uint32_t> loop;
        std::swap(loop, m_.body);
        for (uint32_t i = 0; i < opt_.user_sgprs; ++i) {
            const uint32_t p = m_.id();
            put(cur(), OpAccessChain,
                {m_.ptr(kSCPushConstant, m_.t_u32), p, push_, m_.u32(0),
                 m_.u32(opt_.push_offset + i)});
            store(sgpr(static_cast<uint16_t>(i)), load(m_.t_u32, p));
        }
        for (int k = 0; k < 3; ++k)
            if (opt_.tgid_sgpr[k] >= 0) {
                const uint32_t g = load(m_.t_uvec3, group_id_);
                const uint32_t c = m_.id();
                put(cur(), OpCompositeExtract, {m_.t_u32, c, g, static_cast<uint32_t>(k)});
                store(sgpr(static_cast<uint16_t>(opt_.tgid_sgpr[k])), c);
            }
        if (stage_ == Stage::vertex)
            store(vgpr(0),
                  load(m_.t_u32, vertex_index_)); // v0 = vertex index (base: s2, see VS ABI)
        if (stage_ == Stage::compute) {
            // Local thread ids from the logical thread index t of each lane: wave32,
            // t = LocalInvocationIndex; wave64, t = (index / 32) * 64 + half * 32 + index % 32.
            // v0 = t % X, v1 = (t / X) % Y, v2 = t / (X * Y) (RDNA2 compute initial VGPRs).
            const uint32_t index = load(m_.t_u32, local_index_);
            const uint32_t X = opt_.local_size[0], Y = opt_.local_size[1];
            for (half_ = 0; half_ < (w64_ ? 2u : 1u); ++half_) {
                const uint32_t t = thread_of(index, half_);
                const uint32_t ids[3] = {
                    op2(m_.t_u32, 137 /* OpUMod */, t, m_.u32(X)),
                    op2(m_.t_u32, 137, op2(m_.t_u32, 134, t, m_.u32(X)), m_.u32(Y)),
                    op2(m_.t_u32, 134, t, m_.u32(X * Y))};
                for (uint32_t k = 0; k < opt_.local_id_vgprs && k < 3; ++k)
                    store(vgpr(static_cast<uint16_t>(k)), ids[k]);
            }
            half_ = 0;
        }
        if (stage_ == Stage::compute) {
            // Lanes of threads that exist: the last wave of a workgroup whose size is not a
            // multiple of the wave size is partial (the Vulkan workgroup is rounded up to whole
            // waves; the extra invocations run with their EXEC bits clear).
            const uint32_t index = load(m_.t_u32, local_index_);
            const uint32_t threads = opt_.local_size[0] * opt_.local_size[1] * opt_.local_size[2];
            for (unsigned h = 0; h < (w64_ ? 2u : 1u); ++h)
                store(sgpr(static_cast<uint16_t>(op::kExecLo + h)),
                      ballot(op2(m_.t_bool, OpULessThan, thread_of(index, h), m_.u32(threads))));
            if (opt_.tg_size_sgpr >= 0) { // bits 11:6 wave index, 5:0 waves in the workgroup
                const uint32_t waves = (threads + opt_.wave_size - 1) / opt_.wave_size;
                const uint32_t wave = op2(m_.t_u32, 134 /* OpUDiv */, index, m_.u32(32));
                store(sgpr(static_cast<uint16_t>(opt_.tg_size_sgpr)),
                      op2(m_.t_u32, OpBitwiseOr, op2(m_.t_u32, OpShiftLeftLogical, wave, m_.u32(6)),
                          m_.u32(waves)));
            }
        } else if (stage_ == Stage::vertex) // the invocations present
            store(sgpr(op::kExecLo), ballot(m_.boolean(true)));
        else // covered pixels; helper invocations join when the program sets WQM
            store(sgpr(op::kExecLo),
                  ballot(op1(m_.t_bool, OpLogicalNot, load(m_.t_bool, helper_))));
        if (w64_ && stage_ != Stage::compute)
            store(sgpr(op::kExecHi), m_.u32(half_absent_ ? 0 : 0xffffffffu));
        if (stage_ == Stage::fragment)
            store(kill_, m_.boolean(false));
        store(pc_, m_.u32(0));
        store(scc_, m_.boolean(false));
        put(cur(), OpBranch, {loop_header});
        // Registers never written by the program nor initialised above start at 0.
        std::vector<uint32_t> init;
        std::swap(init, m_.body);
        std::vector<uint32_t> zero;
        std::swap(zero, m_.body);
        for (auto& [code, v] : s_)
            if (code != op::kExecLo && !(w64_ && code == op::kExecHi) && code >= opt_.user_sgprs &&
                !is_tgid(code))
                store(v, m_.u32(0));
        for (auto& [key, v] : v_)
            if (key / 2u >= opt_.local_id_vgprs)
                store(v, m_.u32(0));
        std::swap(zero, m_.body);

        const uint32_t fn = m_.id(), fn_type = m_.id(), entry = m_.id();
        m_.put_global(OpTypeFunction, fn_type, {m_.t_void});
        std::vector<uint32_t> w{0x07230203, 0x00010500, 0, 0, 0};
        for (uint32_t cap :
             {1u, 11u, 61u, 64u, 65u, 5347u}) // Shader Int64 GroupNonUniform Ballot Shuffle PSB
            put(w, OpCapability, {cap});
        if (quad_)
            put(w, OpCapability, {68u}); // GroupNonUniformQuad
        if (u8_ != 0) {
            put(w, OpCapability, {39u});   // Int8
            put(w, OpCapability, {4448u}); // StorageBuffer8BitAccess (core in SPIR-V 1.5)
        }
        if (m_.glsl != 0) {
            auto t = str("GLSL.std.450");
            w.push_back((static_cast<uint32_t>(t.size() + 2) << 16) | OpExtInstImport);
            w.push_back(m_.glsl);
            w.insert(w.end(), t.begin(), t.end());
        }
        put(w, OpMemoryModel, {5348, 1}); // PhysicalStorageBuffer64, GLSL450
        {
            auto name = str("main");
            const uint32_t model = stage_ == Stage::compute  ? 5u
                                   : stage_ == Stage::vertex ? 0u
                                                             : 4u;
            std::vector<uint32_t> ops{model, fn};
            ops.insert(ops.end(), name.begin(), name.end());
            ops.insert(ops.end(), interface_.begin(), interface_.end());
            w.push_back((static_cast<uint32_t>(ops.size() + 1) << 16) | OpEntryPoint);
            w.insert(w.end(), ops.begin(), ops.end());
        }
        // Flattened: thread ids are computed from LocalInvocationIndex (wave64: half the threads).
        const uint32_t threads = opt_.local_size[0] * opt_.local_size[1] * opt_.local_size[2];
        const uint32_t waves = (threads + opt_.wave_size - 1) / opt_.wave_size;
        if (stage_ == Stage::compute) // one 32-wide subgroup per wave
            put(w, OpExecutionMode, {fn, 17, waves * 32, 1, 1});
        if (stage_ == Stage::fragment) {
            put(w, OpExecutionMode, {fn, 7}); // OriginUpperLeft
            if (io_.depth)
                put(w, OpExecutionMode, {fn, 12}); // DepthReplacing
        }
        w.insert(w.end(), m_.decorations.begin(), m_.decorations.end());
        w.insert(w.end(), m_.globals.begin(), m_.globals.end());
        put(w, OpFunction, {m_.t_void, fn, 0, fn_type});
        put(w, OpLabel, {entry});
        w.insert(w.end(), m_.entry_vars.begin(), m_.entry_vars.end());
        w.insert(w.end(), zero.begin(), zero.end());
        w.insert(w.end(), init.begin(), init.end());
        w.insert(w.end(), loop.begin(), loop.end());
        put(w, OpFunctionEnd, {});
        w[3] = m_.id(); // bound
        return w;
    }
    // Logical thread index of half `h` of an invocation: wave32, its LocalInvocationIndex;
    // wave64, (index / 32) * 64 + h * 32 + index % 32.
    uint32_t thread_of(uint32_t index, unsigned h) {
        if (!w64_)
            return index;
        return op2(m_.t_u32, OpIAdd,
                   op2(m_.t_u32, OpIAdd,
                       op2(m_.t_u32, OpIMul, op2(m_.t_u32, 134 /* OpUDiv */, index, m_.u32(32)),
                           m_.u32(64)),
                       m_.u32(32 * h)),
                   op2(m_.t_u32, OpBitwiseAnd, index, m_.u32(31)));
    }
    bool is_tgid(uint16_t code) const {
        if (opt_.tg_size_sgpr >= 0 && code == opt_.tg_size_sgpr)
            return true;
        for (int k = 0; k < 3; ++k)
            if (opt_.tgid_sgpr[k] == code)
                return true;
        return false;
    }

    std::span<const Inst> prog_;
    ComputeOptions opt_;
    Module m_;
    const Inst* in_ = nullptr;
    std::unordered_map<uint32_t, size_t> index_;
    std::vector<size_t> block_start_;
    std::map<size_t, uint32_t> block_of_;
    std::map<uint16_t, uint32_t> s_, v_;
    std::vector<uint32_t> interface_;
    bool w64_ = false;
    uint32_t u8_ = 0, ch_[4] = {0, 0, 0, 0};
    bool quad_ = false;     // GroupNonUniformQuad used (DPP quad_perm)
    uint32_t dpp_src0_ = 0; // DPP16: operand 0 of the instruction being emitted, current half
    unsigned half_ = 0; // wave64: the half of the wave being emitted
    uint32_t local_index_ = 0;
    Stage stage_ = Stage::compute;
    bool half_absent_ = false;
    uint32_t vertex_index_ = 0, helper_ = 0, kill_ = 0, position_ = 0, depth_ = 0;
    std::map<uint32_t, uint32_t> outputs_, inputs_; // location -> variable
    uint32_t mixed_ = 0; // fragment: attributes read both flat and interpolated
    std::set<size_t> interp_p1_; // p1 instructions of accepted interpolation pairs
public:
    StageInterface io_;
    std::map<uint32_t, uint32_t> sample_sites_; // image_sample byte offset -> texture pair

private:
    uint32_t local_id_ = 0, group_id_ = 0, lane_var_ = 0, push_ = 0, push_type_ = 0;
    uint32_t pc_ = 0, scc_ = 0, tmp_ = 0;
    std::string err_; // first operand error of the instruction being emitted
};

std::expected<void, std::string> Translator::emit(const Inst& in, size_t block, uint32_t* next_pc) {
    (void)block;
    if (in.name == nullptr)
        return std::unexpected("unknown opcode");
    if (in.sdwa && in.format != Format::vop1 && in.format != Format::vop2)
        return std::unexpected(std::string("DPP / SDWA not supported: ") + in.name);
    if (in.dpp)
        if (const char* why = dpp_refusal(in))
            return std::unexpected(std::string(why) + ": " + in.name);
    const std::string_view n = in.name;
    if (in.sdwa && (in.dst_unused == 3 || in.sdwa_sel[0] == 7 || in.sdwa_sel[1] == 7 ||
                    in.dst_sel == 7 || n.find("_co") != std::string_view::npos ||
                    n.find("lane") != std::string_view::npos || n == "v_cndmask_b32"))
        return std::unexpected(std::string("SDWA form not supported: ") + in.name);
    static const std::set<std::string_view> kNops = {
        "s_setprio", "s_nop",           "s_waitcnt",  "s_inst_prefetch", "s_clause",
        "v_nop",     "s_waitcnt_vscnt", "s_code_end", "s_dcache_inv", "s_waitcnt_depctr"};
    if (kNops.contains(n))
        return {};
    const uint32_t T = m_.t_u32, B = m_.t_bool;
    auto target_pc = [&]() -> uint32_t {
        const auto it =
            index_.find(static_cast<uint32_t>(int64_t{in.offset} + 4 + int64_t{in.simm16} * 4));
        return m_.u32(block_of_.at(it->second));
    };
    if (n == "s_endpgm") {
        if (stage_ == Stage::fragment) { // pixels whose final export had VM with EXEC clear
            const uint32_t t = m_.id(), merge = m_.id();
            const uint32_t kill = load(m_.t_bool, kill_); // before the merge instruction
            put(cur(), OpSelectionMerge, {merge, 0});
            put(cur(), OpBranchConditional, {kill, t, merge});
            label(t);
            put(cur(), 252 /* OpKill */, {});
            label(merge);
        }
        *next_pc = m_.u32(kDone);
        return {};
    }
    if (in.format == Format::exp)
        return emit_export(in);
    if (in.format == Format::vintrp)
        return emit_interp(in, index_.at(in.offset));
    if (n == "s_branch") {
        *next_pc = target_pc();
        return {};
    }
    if (n.starts_with("s_cbranch_")) {
        uint32_t cond = 0;
        const std::string_view c = n.substr(10);
        if (c == "scc0" || c == "scc1") {
            cond = load(B, scc_);
            if (c == "scc0")
                cond = op1(B, OpLogicalNot, cond);
        } else if (c == "vccz" || c == "vccnz" || c == "execz" || c == "execnz") {
            cond = mask_zero(c.starts_with("vcc") ? op::kVccLo : op::kExecLo);
            if (c.ends_with("nz"))
                cond = op1(B, OpLogicalNot, cond);
        } else {
            return std::unexpected(std::string("unsupported branch ") + in.name);
        }
        *next_pc = select(T, cond, target_pc(), *next_pc);
        return {};
    }
    if (in.format == Format::sopk) {
        if (n == "s_movk_i32") {
            swrite(in.dst, m_.u32(static_cast<uint32_t>(in.simm16)));
            return {};
        }
        // D op simm16: sign-extended for _i32, zero-extended for _u32
        const uint32_t k = m_.u32(n.ends_with("_u32") ? static_cast<uint32_t>(in.simm16) & 0xffff
                                                      : static_cast<uint32_t>(in.simm16));
        if (n == "s_mulk_i32") {
            swrite(in.dst, op2(T, OpIMul, sread(in.dst), k));
            return {};
        }
        if (n == "s_addk_i32") { // SCC: signed overflow
            const uint32_t a = sread(in.dst), r = op2(T, OpIAdd, a, k);
            swrite(in.dst, r);
            const uint32_t sa = op2(T, OpShiftRightLogical, a, m_.u32(31)),
                           sk = op2(T, OpShiftRightLogical, k, m_.u32(31)),
                           sr = op2(T, OpShiftRightLogical, r, m_.u32(31));
            store(scc_, op2(B, OpLogicalAnd, op2(B, OpIEqual, sa, sk), op2(B, OpINotEqual, sr, sa)));
            return {};
        }
        if (n.starts_with("s_cmpk_") && n.size() == 13) {
            const std::string_view rel = n.substr(7, 2);
            const bool sgn = n.ends_with("i32");
            static const std::map<std::string_view, std::pair<uint16_t, uint16_t>> kRel = {
                {"eq", {OpIEqual, OpIEqual}},
                {"lg", {OpINotEqual, OpINotEqual}},
                {"gt", {OpUGreaterThan, OpSGreaterThan}},
                {"ge", {OpUGreaterThanEqual, OpSGreaterThanEqual}},
                {"lt", {OpULessThan, OpSLessThan}},
                {"le", {OpULessThanEqual, OpSLessThanEqual}}};
            const auto it = kRel.find(rel);
            if (it != kRel.end()) {
                store(scc_, op2(B, sgn ? it->second.second : it->second.first, sread(in.dst), k));
                return {};
            }
        }
        return std::unexpected(std::string("unsupported SOPK ") + in.name);
    }
    if (in.format == Format::sop1 || in.format == Format::sop2 || in.format == Format::sopc) {
        const uint32_t a = sread(in.src[0]);
        const uint32_t b = in.format == Format::sop1 ? 0 : sread(in.src[1]);
        auto set_scc = [&](uint32_t cond) {
            store(scc_, cond);
        };
        auto nz = [&](uint32_t v) {
            return op2(B, OpINotEqual, v, m_.u32(0));
        };
        auto logic = [&](uint16_t opc, bool invert_b) {
            const uint32_t bb = invert_b ? op1(T, OpNot, b) : b;
            const uint32_t r = op2(T, opc, a, bb);
            swrite(in.dst, r);
            set_scc(nz(r));
        };
        auto masked = [&](uint32_t x) {
            return op2(T, OpBitwiseAnd, x, m_.u32(31));
        };
        // 64-bit lane-mask and scalar ops (wave64 EXEC/VCC pairs, also valid in wave32).
        {
            static const std::map<std::string_view, uint16_t> kLogic64 = {
                {"s_and_b64", OpBitwiseAnd},
                {"s_or_b64", OpBitwiseOr},
                {"s_xor_b64", OpBitwiseXor},
                {"s_andn2_b64", OpBitwiseAnd},
                {"s_orn2_b64", OpBitwiseOr}};
            const auto lg = kLogic64.find(n);
            if (lg != kLogic64.end() || n == "s_cselect_b64" || n == "s_cmp_eq_u64" ||
                n == "s_cmp_lg_u64") {
                auto [xl, xh] = sread64(in.src[0]);
                auto [yl, yh] = sread64(in.src[1]);
                if (n == "s_cmp_eq_u64" || n == "s_cmp_lg_u64") {
                    const uint32_t eq =
                        op2(B, OpLogicalAnd, op2(B, OpIEqual, xl, yl), op2(B, OpIEqual, xh, yh));
                    set_scc(n == "s_cmp_eq_u64" ? eq : op1(B, OpLogicalNot, eq));
                    return {};
                }
                uint32_t rl = 0, rh = 0;
                if (n == "s_cselect_b64") {
                    const uint32_t c = load(B, scc_);
                    rl = select(T, c, xl, yl);
                    rh = select(T, c, xh, yh);
                } else {
                    if (n == "s_andn2_b64" || n == "s_orn2_b64")
                        yl = op1(T, OpNot, yl), yh = op1(T, OpNot, yh);
                    rl = op2(T, lg->second, xl, yl);
                    rh = op2(T, lg->second, xh, yh);
                }
                swrite(in.dst, rl);
                swrite(static_cast<uint16_t>(in.dst + 1), rh);
                if (n != "s_cselect_b64")
                    set_scc(op2(B, OpLogicalOr, nz(rl), nz(rh)));
                return {};
            }
            if (n == "s_and_saveexec_b64" || n == "s_or_saveexec_b64" ||
                n == "s_andn2_saveexec_b64") {
                auto [xl, xh] = sread64(in.src[0]);
                const uint32_t ol = load(T, sgpr(op::kExecLo)), oh = load(T, sgpr(op::kExecHi));
                auto f = [&](uint32_t x, uint32_t o) {
                    return n == "s_and_saveexec_b64"  ? op2(T, OpBitwiseAnd, x, o)
                           : n == "s_or_saveexec_b64" ? op2(T, OpBitwiseOr, x, o)
                                                      : op2(T, OpBitwiseAnd, x, op1(T, OpNot, o));
                };
                const uint32_t el = f(xl, ol), eh = f(xh, oh);
                swrite(in.dst, ol);
                swrite(static_cast<uint16_t>(in.dst + 1), oh);
                store(sgpr(op::kExecLo), el);
                store(sgpr(op::kExecHi), eh);
                set_scc(op2(B, OpLogicalOr, nz(el), nz(eh)));
                return {};
            }
            if (n == "s_not_b64" || n == "s_wqm_b64" || n == "s_wqm_b32" ||
                n == "s_bcnt1_i32_b64" || n == "s_bcnt1_i32_b32") {
                const bool wide = n.ends_with("b64");
                auto [xl, xh] = wide ? sread64(in.src[0]) : std::pair{a, m_.u32(0)};
                auto wqm = [&](uint32_t x) { // each nibble (quad) with a bit set becomes 0xf
                    uint32_t r = m_.u32(0);
                    for (unsigned q = 0; q < 8; ++q) {
                        const uint32_t nib = op2(T, OpBitwiseAnd, x, m_.u32(0xfu << (4 * q)));
                        r = op2(T, OpBitwiseOr, r,
                                select(T, nz(nib), m_.u32(0xfu << (4 * q)), m_.u32(0)));
                    }
                    return r;
                };
                uint32_t rl = 0, rh = m_.u32(0);
                if (n == "s_not_b64") {
                    rl = op1(T, OpNot, xl);
                    rh = op1(T, OpNot, xh);
                } else if (n.starts_with("s_wqm")) {
                    rl = wqm(xl);
                    if (wide)
                        rh = wqm(xh);
                } else {
                    rl = op1(T, 205 /* OpBitCount */, xl);
                    if (wide)
                        rl = op2(T, OpIAdd, rl, op1(T, 205, xh));
                }
                swrite(in.dst, rl);
                if (n == "s_not_b64" || n == "s_wqm_b64")
                    swrite(static_cast<uint16_t>(in.dst + 1), rh);
                set_scc(op2(B, OpLogicalOr, nz(rl), nz(rh)));
                return {};
            }
        }
        {
            auto r = emit_scalar_ext(in, n, a, b);
            if (!r)
                return std::unexpected(r.error());
            if (*r)
                return {};
        }
        if (n == "s_mov_b32") {
            swrite(in.dst, a);
            return {};
        }
        if (n == "s_mov_b64") {
            if (in.src[0] < 127) {
                swrite(in.dst, a);
                swrite(static_cast<uint16_t>(in.dst + 1),
                       sread(static_cast<uint16_t>(in.src[0] + 1)));
            } else if (in.src[0] >= 240 && in.src[0] <= 248) {
                return std::unexpected("s_mov_b64 with a float inline constant");
            } else { // integer constant / literal: sign-extended
                swrite(in.dst, a);
                const bool neg = in.src[0] >= 193 && in.src[0] <= 208;
                swrite(static_cast<uint16_t>(in.dst + 1), m_.u32(neg ? 0xffffffffu : 0));
            }
            return {};
        }
        if (n == "s_brev_b32") { // SCC unchanged
            swrite(in.dst, op1(T, 204 /* OpBitReverse */, a));
            return {};
        }
        if (n == "s_not_b32") {
            const uint32_t r = op1(T, OpNot, a);
            swrite(in.dst, r);
            set_scc(nz(r));
            return {};
        }
        if (n == "s_and_saveexec_b32" || n == "s_or_saveexec_b32" || n == "s_andn2_saveexec_b32") {
            const uint32_t old = load(T, sgpr(op::kExecLo));
            const uint32_t ex = n == "s_and_saveexec_b32" ? op2(T, OpBitwiseAnd, a, old)
                                : n == "s_or_saveexec_b32"
                                    ? op2(T, OpBitwiseOr, a, old)
                                    : op2(T, OpBitwiseAnd, a, op1(T, OpNot, old));
            swrite(in.dst, old);
            store(sgpr(op::kExecLo), ex);
            set_scc(nz(ex));
            return {};
        }
        if (n == "s_add_u32" || n == "s_addc_u32" || n == "s_sub_u32") {
            const uint32_t A = op1(m_.t_u64, OpUConvert, a), Bv = op1(m_.t_u64, OpUConvert, b);
            uint32_t r64 =
                n == "s_sub_u32" ? op2(m_.t_u64, OpISub, A, Bv) : op2(m_.t_u64, OpIAdd, A, Bv);
            if (n == "s_addc_u32")
                r64 = op2(m_.t_u64, OpIAdd, r64, op1(m_.t_u64, OpUConvert, sread(op::kScc)));
            swrite(in.dst, op1(T, OpUConvert, r64));
            set_scc(
                n == "s_sub_u32"
                    ? op2(B, OpUGreaterThan, b, a)
                    : nz(op1(T, OpUConvert, op2(m_.t_u64, OpShiftRightLogical, r64, m_.u64(32)))));
            return {};
        }
        if (n == "s_add_i32" || n == "s_sub_i32") {
            const uint32_t r = op2(T, n == "s_add_i32" ? OpIAdd : OpISub, a, b);
            swrite(in.dst, r);
            // signed overflow: operands of equal (add) / different (sub) sign and result sign
            // differs
            const uint32_t sa = op2(T, OpShiftRightLogical, a, m_.u32(31)),
                           sb = op2(T, OpShiftRightLogical, b, m_.u32(31));
            const uint32_t sr = op2(T, OpShiftRightLogical, r, m_.u32(31));
            const uint32_t same = op2(B, n == "s_add_i32" ? OpIEqual : OpINotEqual, sa, sb);
            set_scc(op2(B, OpLogicalAnd, same, op2(B, OpINotEqual, sr, sa)));
            return {};
        }
        if (n == "s_and_b32") {
            logic(OpBitwiseAnd, false);
            return {};
        }
        if (n == "s_or_b32") {
            logic(OpBitwiseOr, false);
            return {};
        }
        if (n == "s_xor_b32") {
            logic(OpBitwiseXor, false);
            return {};
        }
        if (n == "s_andn2_b32") {
            logic(OpBitwiseAnd, true);
            return {};
        }
        if (n == "s_orn2_b32") {
            logic(OpBitwiseOr, true);
            return {};
        }
        if (n == "s_lshl_b32" || n == "s_lshr_b32" || n == "s_ashr_i32") {
            const uint32_t r = op2(T,
                                   n == "s_lshl_b32"   ? OpShiftLeftLogical
                                   : n == "s_lshr_b32" ? OpShiftRightLogical
                                                       : OpShiftRightArithmetic,
                                   a, masked(b));
            swrite(in.dst, r);
            set_scc(nz(r));
            return {};
        }
        if (n == "s_bfe_u32") { // offset src1[4:0], width src1[22:16] (width < 32 here)
            const uint32_t w =
                op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, b, m_.u32(16)), m_.u32(0x7f));
            const uint32_t mask =
                select(T, op2(B, OpUGreaterThanEqual, w, m_.u32(32)), m_.u32(~0u),
                       op2(T, OpISub, op2(T, OpShiftLeftLogical, m_.u32(1), m31_(w)), m_.u32(1)));
            const uint32_t r =
                op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, a, masked(b)), mask);
            swrite(in.dst, r);
            set_scc(nz(r));
            return {};
        }
        if (n == "s_mul_i32") {
            swrite(in.dst, op2(T, OpIMul, a, b));
            return {};
        }
        if (n == "s_cselect_b32") {
            swrite(in.dst, select(T, load(B, scc_), a, b));
            return {};
        }
        if (n == "s_bfm_b32") {
            const uint32_t ones =
                op2(T, OpISub, op2(T, OpShiftLeftLogical, m_.u32(1), masked(a)), m_.u32(1));
            swrite(in.dst, op2(T, OpShiftLeftLogical, ones, masked(b)));
            return {};
        }
        struct MinMax {
            std::string_view name;
            uint16_t cmp;
        };
        for (const MinMax& mm :
             {MinMax{"s_min_u32", OpULessThan}, MinMax{"s_max_u32", OpUGreaterThan},
              MinMax{"s_min_i32", OpSLessThan}, MinMax{"s_max_i32", OpSGreaterThan}})
            if (n == mm.name) {
                const uint32_t c = op2(B, mm.cmp, a, b);
                swrite(in.dst, select(T, c, a, b));
                set_scc(c);
                return {};
            }
        if (n.starts_with("s_cmp_")) {
            static const std::map<std::string_view, uint16_t> kCmp = {
                {"s_cmp_eq_u32", OpIEqual},       {"s_cmp_lg_u32", OpINotEqual},
                {"s_cmp_lt_u32", OpULessThan},    {"s_cmp_le_u32", OpULessThanEqual},
                {"s_cmp_gt_u32", OpUGreaterThan}, {"s_cmp_ge_u32", OpUGreaterThanEqual},
                {"s_cmp_eq_i32", OpIEqual},       {"s_cmp_lg_i32", OpINotEqual},
                {"s_cmp_lt_i32", OpSLessThan},    {"s_cmp_le_i32", OpSLessThanEqual},
                {"s_cmp_gt_i32", OpSGreaterThan}, {"s_cmp_ge_i32", OpSGreaterThanEqual}};
            const auto it = kCmp.find(n);
            if (it == kCmp.end())
                return std::unexpected(std::string("unsupported scalar compare ") + in.name);
            set_scc(op2(B, it->second, a, b));
            return {};
        }
        return std::unexpected(std::string("unsupported scalar ALU ") + in.name);
    }
    if (in.format == Format::smem) {
        const bool buffer = n.starts_with("s_buffer_load_dword");
        if (!buffer && !n.starts_with("s_load_dword"))
            return std::unexpected(std::string("unsupported SMEM ") + in.name);
        const std::string_view suffix = n.substr(buffer ? 19 : 12);
        const unsigned count =
            suffix.empty() ? 1 : static_cast<unsigned>(std::stoul(std::string(suffix.substr(1))));
        const uint32_t lo = load(T, sgpr(in.sbase));
        uint32_t hi = load(T, sgpr(static_cast<uint16_t>(in.sbase + 1)));
        uint32_t limit = 0; // bytes, 64-bit
        if (buffer) {
            const uint32_t d1 = hi;
            hi = op2(T, OpBitwiseAnd, hi, m_.u32(0xffff));
            const uint32_t records = op1(m_.t_u64, OpUConvert, load(T, sgpr(static_cast<uint16_t>(in.sbase + 2))));
            const uint32_t stride = op1(m_.t_u64, OpUConvert,
                op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, d1, m_.u32(16)), m_.u32(0x3fff)));
            // num_records counts bytes when the stride is 0, else elements of `stride` bytes (the
            // title's own constant buffer V# has stride 16 and 6 records for 96 bytes and its shaders
            // read well past byte 6: bytes-only would make every such read out of range).
            limit = select(m_.t_u64, op2(m_.t_bool, OpINotEqual, stride, m_.u64(0)),
                           op2(m_.t_u64, OpIMul, stride, records), records);
        }
        const uint32_t base = addr64(lo, hi);
        uint32_t off = m_.u32(static_cast<uint32_t>(in.mem_offset));
        if (in.soffset != op::kNull)
            off = op2(T, OpIAdd, off, sread(in.soffset));
        for (unsigned i = 0; i < count; ++i) {
            const uint32_t o = op2(T, OpIAdd, off, m_.u32(4 * i));
            const uint32_t a = op2(m_.t_u64, OpIAdd, base, op1(m_.t_u64, OpUConvert, o));
            if (!buffer) {
                swrite(static_cast<uint16_t>(in.sdata + i), mem_load(a));
                continue;
            }
            // V# bounds: dwords past num_records (bytes, stride 0) read 0
            store(tmp_, m_.u32(0));
            const uint32_t inside = op2(B, OpULessThanEqual,
                                        op1(m_.t_u64, OpUConvert, op2(T, OpIAdd, o, m_.u32(4))), limit);
            if_then(inside, [&] { store(tmp_, mem_load(a)); });
            swrite(static_cast<uint16_t>(in.sdata + i), load(T, tmp_));
        }
        return {};
    }
    if (n == "s_barrier") {
        if (stage_ != Stage::compute)
            return std::unexpected("s_barrier outside a compute program");
        barrier(2 /* Workgroup */);
        return {};
    }
    if (in.format == Format::ds) {
        for (half_ = 0; half_ < (w64_ ? 2u : 1u); ++half_) {
            auto r = emit_ds(in, n);
            if (!r) {
                half_ = 0;
                return r;
            }
        }
        half_ = 0;
        barrier(3 /* Subgroup */); // the wave's later LDS accesses see this one's
        return {};
    }
    if (w64_ &&
        (in.format == Format::global || in.format == Format::mimg || in.format == Format::mubuf ||
         in.format == Format::vop1 || in.format == Format::vop2 || in.format == Format::vopc ||
         in.format == Format::vop3 || in.format == Format::vop3p) &&
        n != "v_readfirstlane_b32" && n != "v_readlane_b32") {
        // wave64: the per-lane work of each half of the wave, in turn (graphics stages: only the
        // lower half exists, see check_partial_wave64).
        for (half_ = 0; half_ < (half_absent_ ? 1u : 2u); ++half_) {
            auto r = emit_lanes(in, n);
            if (!r) {
                half_ = 0;
                return r;
            }
        }
        half_ = 0;
        return {};
    }
    return emit_lanes(in, n);
}

std::expected<void, std::string> Translator::emit_lanes(const Inst& in, std::string_view n) {
    const uint32_t T = m_.t_u32;
    // DPP: operand 0 once per half, in the instruction's first block (subgroup operations in
    // uniform control flow), before anything is written.
    dpp_src0_ = in.dpp ? dpp_operand(in) : 0;
    if (in.format == Format::global) {
        const bool st = n.starts_with("global_store_dword"),
                   ld = n.starts_with("global_load_dword");
        if (!st && !ld)
            return std::unexpected(std::string("unsupported GLOBAL ") + in.name);
        const std::string_view suffix = n.substr(st ? 18 : 17);
        const unsigned count = suffix.empty() ? 1 : static_cast<unsigned>(suffix[1] - '0');
        uint32_t a = 0;
        if (in.saddr != op::kNull && in.saddr != 0x7f)
            a = op2(
                m_.t_u64, OpIAdd,
                addr64(load(T, sgpr(in.saddr)), load(T, sgpr(static_cast<uint16_t>(in.saddr + 1)))),
                op1(m_.t_u64, OpUConvert, load(T, vgpr(in.vaddr))));
        else
            a = addr64(load(T, vgpr(in.vaddr)), load(T, vgpr(static_cast<uint16_t>(in.vaddr + 1))));
        a = op2(m_.t_u64, OpIAdd, a,
                m_.u64(static_cast<uint64_t>(static_cast<int64_t>(in.mem_offset))));
        const uint32_t addr = a;
        if_then(exec_bit(), [&] {
            for (unsigned i = 0; i < count; ++i) {
                const uint32_t ai = op2(m_.t_u64, OpIAdd, addr, m_.u64(4ull * i));
                if (st)
                    mem_store(ai, load(T, vgpr(static_cast<uint16_t>(in.vdata + i))));
                else
                    store(vgpr(static_cast<uint16_t>(in.dst - op::kVgpr + i)), mem_load(ai));
            }
        });
        return {};
    }
    if (in.format == Format::mubuf &&
        (n.starts_with("buffer_load_dword") || n.starts_with("buffer_store_dword")))
        return emit_buffer(in, n);
    if (in.format == Format::mubuf && (n.starts_with("buffer_load_format_") || n.starts_with("buffer_store_format_")) &&
        n.find("d16") == std::string_view::npos)
        return emit_buffer_format(in, n);
    if (in.format == Format::mtbuf && n.starts_with("tbuffer_load_format_") &&
        n.find("d16") == std::string_view::npos)
        return emit_buffer(in, n);
    if (in.format == Format::mimg && (n == "image_load" || n == "image_store"))
        return emit_image(in, n);
    if (in.format == Format::mimg &&
        (n == "image_sample" || n == "image_sample_lz" || n == "image_sample_l"))
        return emit_sample(in, n);
    if (in.format == Format::vop1 || in.format == Format::vop2 || in.format == Format::vopc ||
        in.format == Format::vop3 || in.format == Format::vop3p)
        return emit_valu(in, n);
    return std::unexpected(std::string("unsupported instruction ") + in.name);
}

// Batch-1 scalar instructions (title compute census), from the AMD RDNA2 ISA guide's
// descriptions: s_mul_hi, s_lshlN_add (SCC carry), s_nor / s_nand / s_xnor (32 and 64 bits),
// s_andn2_wrexec, s_bfm_b64, s_pack_*, s_ff1, 64-bit shifts, s_absdiff, s_bitcmp, s_bitset.
std::expected<bool, std::string> Translator::emit_scalar_ext(const Inst& in, std::string_view n,
                                                             uint32_t a, uint32_t b) {
    const uint32_t T = m_.t_u32, B = m_.t_bool, U64 = m_.t_u64;
    auto nz = [&](uint32_t v) { return op2(B, OpINotEqual, v, m_.u32(0)); };
    auto nz64 = [&](uint32_t v) { return op2(B, OpINotEqual, v, m_.u64(0)); };
    if (n == "s_mul_hi_u32" || n == "s_mul_hi_i32") {
        const uint16_t ext = n == "s_mul_hi_u32" ? OpUConvert : 114 /* OpSConvert */;
        const uint32_t p = op2(U64, OpIMul, op1(U64, ext, a), op1(U64, ext, b));
        swrite(in.dst, split64(p).second);
        return true;
    }
    if (n.starts_with("s_lshl") && n.ends_with("_add_u32") && n.size() == 15) {
        const uint32_t p = op2(U64, OpIAdd,
                               op2(U64, OpShiftLeftLogical, op1(U64, OpUConvert, a), m_.u64(static_cast<uint64_t>(n[6] - '0'))),
                               op1(U64, OpUConvert, b));
        const auto [lo, hi] = split64(p);
        swrite(in.dst, lo);
        store(scc_, nz(hi));
        return true;
    }
    if (n == "s_nor_b32" || n == "s_nand_b32" || n == "s_xnor_b32") {
        const uint16_t o = n == "s_nor_b32" ? OpBitwiseOr : n == "s_nand_b32" ? OpBitwiseAnd : OpBitwiseXor;
        const uint32_t r = op1(T, OpNot, op2(T, o, a, b));
        swrite(in.dst, r);
        store(scc_, nz(r));
        return true;
    }
    auto write64 = [&](uint32_t v) {
        const auto [lo, hi] = split64(v);
        swrite(in.dst, lo);
        swrite(static_cast<uint16_t>(in.dst + 1), hi);
    };
    if (n == "s_nor_b64" || n == "s_nand_b64" || n == "s_xnor_b64") {
        const auto [xl, xh] = sread64(in.src[0]);
        const auto [yl, yh] = sread64(in.src[1]);
        const uint16_t o = n == "s_nor_b64" ? OpBitwiseOr : n == "s_nand_b64" ? OpBitwiseAnd : OpBitwiseXor;
        const uint32_t r = op1(U64, OpNot, op2(U64, o, u64_of(xl, xh), u64_of(yl, yh)));
        write64(r);
        store(scc_, nz64(r));
        return true;
    }
    if (n == "s_lshl_b64" || n == "s_lshr_b64" || n == "s_ashr_i64") {
        const auto [xl, xh] = sread64(in.src[0]);
        const uint32_t sh = op1(U64, OpUConvert, op2(T, OpBitwiseAnd, b, m_.u32(63)));
        const uint16_t o = n == "s_lshl_b64" ? OpShiftLeftLogical : n == "s_lshr_b64" ? OpShiftRightLogical
                                                                                    : OpShiftRightArithmetic;
        const uint32_t r = op2(U64, o, u64_of(xl, xh), sh);
        write64(r);
        store(scc_, nz64(r));
        return true;
    }
    if (n == "s_bfm_b64") { // ((1 << S0[5:0]) - 1) << S1[5:0]; SCC unchanged
        const uint32_t w = op1(U64, OpUConvert, op2(T, OpBitwiseAnd, a, m_.u32(63)));
        const uint32_t ones = op2(U64, OpISub, op2(U64, OpShiftLeftLogical, m_.u64(1), w), m_.u64(1));
        write64(op2(U64, OpShiftLeftLogical, ones,
                    op1(U64, OpUConvert, op2(T, OpBitwiseAnd, b, m_.u32(63)))));
        return true;
    }
    if (n == "s_andn2_wrexec_b32" || n == "s_andn2_wrexec_b64") { // EXEC = S0 & ~EXEC; D = EXEC
        const bool wide = n.ends_with("b64");
        if (wide && !w64_)
            return std::unexpected("s_andn2_wrexec_b64 in a wave32 program");
        const uint32_t el = op2(T, OpBitwiseAnd, a, op1(T, OpNot, load(T, sgpr(op::kExecLo))));
        uint32_t any = nz(el);
        store(sgpr(op::kExecLo), el);
        swrite(in.dst, el);
        if (wide) {
            const uint32_t xh = sread64(in.src[0]).second;
            const uint32_t eh = op2(T, OpBitwiseAnd, xh, op1(T, OpNot, load(T, sgpr(op::kExecHi))));
            store(sgpr(op::kExecHi), eh);
            swrite(static_cast<uint16_t>(in.dst + 1), eh);
            any = op2(B, OpLogicalOr, any, nz(eh));
        }
        store(scc_, any);
        return true;
    }
    if (n == "s_pack_ll_b32_b16" || n == "s_pack_lh_b32_b16" || n == "s_pack_hh_b32_b16") {
        const uint32_t lo = n == "s_pack_hh_b32_b16" ? op2(T, OpShiftRightLogical, a, m_.u32(16))
                                                      : op2(T, OpBitwiseAnd, a, m_.u32(0xffff));
        const uint32_t hi = n == "s_pack_ll_b32_b16" ? op2(T, OpShiftLeftLogical, b, m_.u32(16))
                                                      : op2(T, OpBitwiseAnd, b, m_.u32(0xffff0000u));
        swrite(in.dst, op2(T, OpBitwiseOr, lo, hi));
        return true;
    }
    if (n == "s_ff1_i32_b32") { // FindILsb: -1 for 0; SCC unchanged
        swrite(in.dst, glsl(T, kGlslFindLsb, {a}));
        return true;
    }
    if (n == "s_ff1_i32_b64") {
        const auto [xl, xh] = sread64(in.src[0]);
        const uint32_t hi = select(T, nz(xh), op2(T, OpIAdd, glsl(T, kGlslFindLsb, {xh}), m_.u32(32)),
                                   m_.u32(0xffffffffu));
        swrite(in.dst, select(T, nz(xl), glsl(T, kGlslFindLsb, {xl}), hi));
        return true;
    }
    if (n == "s_absdiff_i32") {
        const uint32_t d = op2(T, OpISub, a, b);
        const uint32_t r = select(T, op2(B, OpSLessThan, a, b), op2(T, OpISub, b, a), d);
        swrite(in.dst, r);
        store(scc_, nz(r));
        return true;
    }
    if (n == "s_bitcmp0_b32" || n == "s_bitcmp1_b32") {
        const uint32_t bit = op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, a, m31_(b)), m_.u32(1));
        store(scc_, op2(B, OpIEqual, bit, m_.u32(n == "s_bitcmp1_b32" ? 1 : 0)));
        return true;
    }
    if (n == "s_bitset0_b32" || n == "s_bitset1_b32") { // D[S0[4:0]] = 0 / 1
        const uint32_t bit = op2(T, OpShiftLeftLogical, m_.u32(1), m31_(a));
        const uint32_t old = sread(in.dst);
        swrite(in.dst, n == "s_bitset1_b32" ? op2(T, OpBitwiseOr, old, bit)
                                            : op2(T, OpBitwiseAnd, old, op1(T, OpNot, bit)));
        return true;
    }
    return false;
}

// LDS (AMD RDNA2 ISA guide, chapter 11): address = VGPR addr + offset (offset1:offset0, 16 bits);
// read2 / write2: offset0 / offset1 count elements (x 64 for st64). Dwords at or past lds_bytes
// read 0 and drop writes (as the interpreter: hypothesis). Addresses are taken as aligned (dword
// index = address >> 2; the interpreter refuses misaligned ones). Sub-dword writes are atomic
// and / or on their dword, so lanes writing different bytes of one dword do not race; 32-bit
// atomics are SPIR-V atomics (Workgroup scope, relaxed: the subgroup barrier after the
// instruction orders them).
std::expected<void, std::string> Translator::emit_ds(const Inst& in, std::string_view n) {
    const uint32_t T = m_.t_u32, B = m_.t_bool;
    if (in.gds)
        return std::unexpected("GDS not supported");
    if (stage_ != Stage::compute)
        return std::unexpected("LDS outside a compute program");
    if (opt_.lds_bytes < 4)
        return std::unexpected("LDS instruction with no LDS allocated (lds_bytes)");
    if (lds_ == 0) {
        lds_dwords_ = opt_.lds_bytes / 4;
        const uint32_t arr = m_.id();
        m_.put_global(OpTypeArray, arr, {T, m_.u32(lds_dwords_)});
        lds_ = m_.global_var(4 /* Workgroup */, arr);
        interface_.push_back(lds_);
    }
    const uint32_t offset = static_cast<uint32_t>(in.mem_offset) & 0xffff;
    const uint16_t vdst = static_cast<uint16_t>(in.dst - op::kVgpr), d0 = in.vdata, d1 = in.src[1];
    const uint32_t scope = m_.u32(2 /* Workgroup */), relaxed = m_.u32(0);
    auto inside = [&](uint32_t index) { return op2(B, OpULessThan, index, m_.u32(lds_dwords_)); };
    auto read_dword = [&](uint32_t index) { // 0 out of range
        store(tmp_, m_.u32(0));
        if_then(inside(index), [&] { store(tmp_, load(T, lds_ptr(index))); });
        return load(T, tmp_);
    };
    auto write_dword = [&](uint32_t index, uint32_t value) {
        if_then(inside(index), [&] { store(lds_ptr(index), value); });
    };
    auto atomic = [&](uint16_t opcode, uint32_t index, uint32_t value) {
        const uint32_t r = m_.id();
        put(cur(), opcode, {T, r, lds_ptr(index), scope, relaxed, value});
        return r;
    };
    const uint32_t base = load(T, vgpr(in.vaddr));
    const uint32_t active = exec_bit();
    if (n.starts_with("ds_read2") || n.starts_with("ds_write2")) {
        const bool rd = n.starts_with("ds_read2"), b64 = n.ends_with("b64");
        if (!b64 && !n.ends_with("b32"))
            return std::unexpected(std::string("unsupported LDS instruction ") + in.name);
        const uint32_t size = b64 ? 8 : 4, scale = size * (n.find("st64") != n.npos ? 64 : 1);
        const uint32_t offs[2] = {(offset & 0xff) * scale, (offset >> 8) * scale};
        std::vector<std::pair<uint16_t, uint32_t>> results; // (VGPR, value) after the reads
        if_then(active, [&] {
            for (unsigned k = 0; k < 2; ++k) {
                const uint32_t index = op2(T, OpShiftRightLogical,
                                           op2(T, OpIAdd, base, m_.u32(offs[k])), m_.u32(2));
                for (unsigned i = 0; i < size / 4; ++i) {
                    const uint32_t at = op2(T, OpIAdd, index, m_.u32(i));
                    if (rd)
                        store(vgpr(static_cast<uint16_t>(vdst + k * (size / 4) + i)), read_dword(at));
                    else
                        write_dword(at, load(T, vgpr(static_cast<uint16_t>((k ? d1 : d0) + i))));
                }
            }
        });
        return {};
    }
    const uint32_t a = op2(T, OpIAdd, base, m_.u32(offset));
    const uint32_t index = op2(T, OpShiftRightLogical, a, m_.u32(2));
    if (n.starts_with("ds_read_")) {
        const std::string_view t = n.substr(8);
        if (t == "b32" || t == "b64" || t == "b96" || t == "b128") {
            const unsigned count = t == "b32" ? 1 : t == "b64" ? 2 : t == "b96" ? 3 : 4;
            if_then(active, [&] {
                for (unsigned i = 0; i < count; ++i)
                    store(vgpr(static_cast<uint16_t>(vdst + i)),
                          read_dword(op2(T, OpIAdd, index, m_.u32(i))));
            });
            return {};
        }
        static const std::set<std::string_view> kSub = {
            "u8", "i8", "u16", "i16", "u8_d16", "u8_d16_hi", "i8_d16", "i8_d16_hi", "u16_d16", "u16_d16_hi"};
        if (!kSub.contains(t))
            return std::unexpected(std::string("unsupported LDS instruction ") + in.name);
        const bool byte = t.starts_with("u8") || t.starts_with("i8"), sign = t.starts_with("i");
        const unsigned bits = byte ? 8 : 16;
        if_then(active, [&] {
            const uint32_t shift = op2(T, OpShiftLeftLogical,
                                       op2(T, OpBitwiseAnd, a, m_.u32(byte ? 3 : 2)), m_.u32(3));
            const uint32_t word = read_dword(index);
            // field at `shift`: shift it to the top, then down with or without the sign
            const uint32_t up = op2(T, OpShiftLeftLogical, word,
                                    op2(T, OpISub, m_.u32(32 - bits), shift));
            uint32_t v = op2(T, sign ? OpShiftRightArithmetic : OpShiftRightLogical, up,
                             m_.u32(32 - bits));
            const uint32_t old = load(T, vgpr(vdst));
            if (t.ends_with("_d16_hi"))
                v = op2(T, OpBitwiseOr, op2(T, OpBitwiseAnd, old, m_.u32(0xffff)),
                        op2(T, OpShiftLeftLogical, v, m_.u32(16)));
            else if (t.ends_with("_d16"))
                v = op2(T, OpBitwiseOr, op2(T, OpBitwiseAnd, old, m_.u32(0xffff0000u)),
                        op2(T, OpBitwiseAnd, v, m_.u32(0xffff)));
            store(vgpr(vdst), v);
        });
        return {};
    }
    if (n.starts_with("ds_write_")) {
        const std::string_view t = n.substr(9);
        if (t == "b32" || t == "b64" || t == "b96" || t == "b128") {
            const unsigned count = t == "b32" ? 1 : t == "b64" ? 2 : t == "b96" ? 3 : 4;
            if_then(active, [&] {
                for (unsigned i = 0; i < count; ++i)
                    write_dword(op2(T, OpIAdd, index, m_.u32(i)),
                                load(T, vgpr(static_cast<uint16_t>(d0 + i))));
            });
            return {};
        }
        if (t != "b8" && t != "b16" && t != "b8_d16_hi" && t != "b16_d16_hi")
            return std::unexpected(std::string("unsupported LDS instruction ") + in.name);
        const bool byte = t.starts_with("b8");
        const uint32_t field = byte ? 0xffu : 0xffffu;
        if_then(active, [&] {
            uint32_t data = load(T, vgpr(d0));
            if (t.ends_with("_d16_hi"))
                data = op2(T, OpShiftRightLogical, data, m_.u32(16));
            data = op2(T, OpBitwiseAnd, data, m_.u32(field));
            const uint32_t shift = op2(T, OpShiftLeftLogical,
                                       op2(T, OpBitwiseAnd, a, m_.u32(byte ? 3 : 2)), m_.u32(3));
            const uint32_t mask = op2(T, OpShiftLeftLogical, m_.u32(field), shift);
            if_then(inside(index), [&] {
                atomic(240 /* OpAtomicAnd */, index, op1(T, OpNot, mask));
                atomic(241 /* OpAtomicOr */, index, op2(T, OpShiftLeftLogical, data, shift));
            });
        });
        return {};
    }
    // 32-bit atomics
    static const std::map<std::string_view, uint16_t> kAtomic = {
        {"add", 234}, {"sub", 235}, {"min_i32", 236}, {"min_u32", 237}, {"max_i32", 238},
        {"max_u32", 239}, {"and", 240}, {"or", 241}, {"xor", 242}, {"wrxchg", 229}, {"cmpst", 230}};
    std::string_view op = n.substr(3);
    const bool rtn = op.find("_rtn_") != op.npos;
    std::string key(op.substr(0, op.find('_')));
    if (key == "min" || key == "max")
        key += n.ends_with("i32") ? "_i32" : "_u32";
    const auto it = kAtomic.find(key);
    if (it == kAtomic.end() || !(n.ends_with("_u32") || n.ends_with("_i32") || n.ends_with("_b32")))
        return std::unexpected(std::string("unsupported LDS instruction ") + in.name);
    if_then(active, [&] {
        store(tmp_, m_.u32(0));
        if_then(inside(index), [&] {
            const uint32_t x = load(T, vgpr(d0));
            uint32_t r;
            if (it->second == 230) { // cmpst: DATA0 compare value, DATA1 new value
                r = m_.id();
                put(cur(), 230, {T, r, lds_ptr(index), scope, relaxed, relaxed, load(T, vgpr(d1)), x});
            } else {
                r = atomic(it->second, index, x);
            }
            store(tmp_, r);
        });
        if (rtn)
            store(vgpr(vdst), load(T, tmp_));
    });
    return {};
}

// image_load / image_store on linear (SW mode 0) 1D/2D/3D/2D array images described by a T# in 8
// SGPRs (AMD RDNA2 ISA guide, table 45; formats of table 47: 1 8_UNORM, 20 32_UINT, 22 32_FLOAT,
// 56 8_8_8_8_UNORM, 71 16_16_16_16_FLOAT (stores rounded to nearest even, as the interpreter),
// 77 32_32_32_32_FLOAT). Texel address = base + ((z * height + y) * width + x)
// * bytes, z the 3D slice / array layer (third address VGPR, below T# DEPTH + 1); linear layout
// without separate row / slice pitches: ASSUMED; the title's tiled layouts are not handled.
// Level 0 only (image_load_mip is not supported).
// Loads: 4 channels (missing ones 0, 0, 0, 1), dst_sel, one VGPR per dmask bit; out of bounds,
// a tiled layout or another format read 0. Stores: one VGPR per dmask bit; dropped out of bounds
// or for an unsupported layout / format.
std::expected<void, std::string> Translator::emit_image(const Inst& in, std::string_view n) {
    const uint32_t T = m_.t_u32, B = m_.t_bool, F = m_.t_f32;
    if (in.dim > 2 && in.dim != 5)
        return std::unexpected("image dimension not supported: " + std::to_string(in.dim));
    const bool layered = in.dim == 2 || in.dim == 5; // z: 3D slice or 2D array layer
    for (auto& c : ch_)
        if (c == 0)
            c = var(T);
    const uint16_t r = static_cast<uint16_t>(in.srsrc * 4);
    uint32_t d[4];
    for (unsigned k = 0; k < 4; ++k)
        d[k] = load(T, sgpr(static_cast<uint16_t>(r + k)));
    auto bitsf = [&](uint32_t v, unsigned lo, unsigned width) {
        return op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, v, m_.u32(lo)),
                   m_.u32(width == 32 ? ~0u : (1u << width) - 1));
    };
    const uint32_t base =
        op2(m_.t_u64, OpShiftLeftLogical, addr64(d[0], bitsf(d[1], 0, 8)), m_.u64(8));
    const uint32_t format = bitsf(d[1], 20, 9);
    const uint32_t width = op2(T, OpIAdd,
                               op2(T, OpBitwiseOr, bitsf(d[1], 30, 2),
                                   op2(T, OpShiftLeftLogical, bitsf(d[2], 0, 14), m_.u32(2))),
                               m_.u32(1));
    const uint32_t height = op2(T, OpIAdd, bitsf(d[2], 14, 16), m_.u32(1));
    const uint32_t linear = op2(B, OpIEqual, bitsf(d[3], 20, 5), m_.u32(0));
    const uint32_t x = load(T, vgpr(in.vaddr));
    const uint32_t y = in.dim != 0 ? load(T, vgpr(mimg_address(in, 1))) : m_.u32(0);
    const uint32_t z = layered ? load(T, vgpr(mimg_address(in, 2))) : m_.u32(0);
    uint32_t inside =
        op2(B, OpLogicalAnd, op2(B, OpULessThan, x, width), op2(B, OpULessThan, y, height));
    if (layered) { // T# DEPTH (word 4 bits 12:0) + 1 slices / layers
        const uint32_t depth = op2(T, OpIAdd,
                                   bitsf(load(T, sgpr(static_cast<uint16_t>(r + 4))), 0, 13), m_.u32(1));
        inside = op2(B, OpLogicalAnd, inside, op2(B, OpULessThan, z, depth));
    }
    const uint32_t texel =
        op2(T, OpIAdd, op2(T, OpIMul, op2(T, OpIAdd, op2(T, OpIMul, z, height), y), width), x);
    auto is = [&](uint32_t f) {
        return op2(B, OpIEqual, format, m_.u32(f));
    };
    const uint32_t bpp = select(T, is(1), m_.u32(1),
                                select(T, is(77), m_.u32(16), select(T, is(71), m_.u32(8), m_.u32(4))));
    const uint32_t at =
        op2(m_.t_u64, OpIAdd, base, op1(m_.t_u64, OpUConvert, op2(T, OpIMul, texel, bpp)));
    const uint32_t ok = op2(B, OpLogicalAnd, op2(B, OpLogicalAnd, exec_bit(), inside), linear);
    auto byte_at = [&](unsigned k) {
        return op2(m_.t_u64, OpIAdd, at, m_.u64(k));
    };
    auto word_at = [&](unsigned k) {
        return op2(m_.t_u64, OpIAdd, at, m_.u64(4ull * k));
    };
    if (n == "image_load") {
        for (unsigned k = 0; k < 4; ++k)
            store(ch_[k], m_.u32(0));
        auto unorm = [&](uint32_t byte) { return unorm8(byte); };
        if_then(op2(B, OpLogicalAnd, ok, is(1)), [&] {
            store(ch_[0], unorm(mem_load8(at)));
            store(ch_[3], m_.u32(0x3f800000));
        });
        if_then(op2(B, OpLogicalAnd, ok, is(56)), [&] {
            for (unsigned k = 0; k < 4; ++k)
                store(ch_[k], unorm(mem_load8(byte_at(k))));
        });
        if_then(op2(B, OpLogicalAnd, ok, op2(B, OpLogicalOr, is(20), is(22))), [&] {
            store(ch_[0], mem_load(at));
            store(ch_[3], select(T, is(20), m_.u32(1), m_.u32(0x3f800000)));
        });
        if_then(op2(B, OpLogicalAnd, ok, is(71)), [&] {
            for (unsigned w = 0; w < 2; ++w) {
                const uint32_t pair = mem_load(word_at(w));
                store(ch_[2 * w], f16_to_f32(op2(T, OpBitwiseAnd, pair, m_.u32(0xffff))));
                store(ch_[2 * w + 1], f16_to_f32(op2(T, OpShiftRightLogical, pair, m_.u32(16))));
            }
        });
        if_then(op2(B, OpLogicalAnd, ok, is(77)), [&] {
            for (unsigned k = 0; k < 4; ++k)
                store(ch_[k], mem_load(word_at(k)));
        });
        // dst_sel: 0 -> 0, 1 -> 1, 4..7 -> R, G, B, A (out of bounds: all 0)
        uint32_t chans[4];
        for (unsigned k = 0; k < 4; ++k)
            chans[k] = load(T, ch_[k]);
        uint32_t out[4];
        for (unsigned k = 0; k < 4; ++k) {
            const uint32_t sel = bitsf(d[3], 3 * k, 3);
            uint32_t v = m_.u32(0);
            for (unsigned s = 4; s < 8; ++s)
                v = select(T, op2(B, OpIEqual, sel, m_.u32(s)), chans[s - 4], v);
            const uint32_t one = select(T, is(20), m_.u32(1), m_.u32(0x3f800000));
            v = select(T, op2(B, OpIEqual, sel, m_.u32(1)), one, v);
            out[k] = select(T, inside, v, m_.u32(0));
        }
        const uint32_t active = exec_bit();
        unsigned dst = 0;
        for (unsigned k = 0; k < 4; ++k)
            if ((in.dmask >> k) & 1)
                vwrite(static_cast<uint16_t>(in.vdata + dst++), out[k], active);
        return {};
    }
    // image_store
    uint32_t chans[4] = {m_.u32(0), m_.u32(0), m_.u32(0), m_.u32(0x3f800000)};
    unsigned src = 0;
    for (unsigned k = 0; k < 4; ++k)
        if ((in.dmask >> k) & 1)
            chans[k] = load(T, vgpr(static_cast<uint16_t>(in.vdata + src++)));
    auto to_unorm8 = [&](uint32_t bits) {
        // NMin(NMax(x, 0), 1): NaN -> 0, as the interpreter's fmin(fmax(x, 0), 1)
        const uint32_t f =
            glsl(F, kGlslFMin, {glsl(F, kGlslFMax, {as_f(bits), m_.f32(0)}), m_.f32(0x3f800000)});
        const uint32_t scaled =
            op2(F, OpFAdd, op2(F, OpFMul, f, m_.f32(0x437f0000)), m_.f32(0x3f000000));
        return op1(T, OpConvertFToU, glsl(F, 8 /* Floor */, {scaled}));
    };
    if_then(op2(B, OpLogicalAnd, ok, is(1)), [&] { mem_store8(at, to_unorm8(chans[0])); });
    if_then(op2(B, OpLogicalAnd, ok, is(56)), [&] {
        for (unsigned k = 0; k < 4; ++k)
            mem_store8(byte_at(k), to_unorm8(chans[k]));
    });
    if_then(op2(B, OpLogicalAnd, ok, op2(B, OpLogicalOr, is(20), is(22))),
            [&] { mem_store(at, chans[0]); });
    if_then(op2(B, OpLogicalAnd, ok, is(71)), [&] {
        for (unsigned w = 0; w < 2; ++w)
            mem_store(word_at(w), op2(T, OpBitwiseOr, f16_rne(as_f(chans[2 * w])),
                                      op2(T, OpShiftLeftLogical, f16_rne(as_f(chans[2 * w + 1])), m_.u32(16))));
    });
    if_then(op2(B, OpLogicalAnd, ok, is(77)), [&] {
        for (unsigned k = 0; k < 4; ++k)
            mem_store(word_at(k), chans[k]);
    });
    return {};
}

// image_sample / image_sample_lz / image_sample_l (explicit LOD after the coordinates), 2D, 3D and
// 2D array (TextureBinding::dim), through the texture binding pair (set 0 binding 0 sampled
// image, binding 1 sampler; StageInterface::textures says which T# / S# the runtime binds,
// translate_stage checks that there is one pair). The sample is taken in every invocation,
// helpers included and regardless of EXEC: implicit derivatives come from the quad's coordinate
// VGPRs (the title's compiler computes coordinates in WQM and samples with the exact EXEC, which
// is only correct if the hardware does the same; hypothesis, not stated in the ISA guide).
// Only the result is written by EXEC. Implicit LOD in pixel shaders only.
std::expected<void, std::string> Translator::emit_sample(const Inst& in, std::string_view n) {
    const uint32_t F = m_.t_f32;
    const bool lz = n == "image_sample_lz", explicit_lod = n == "image_sample_l";
    // MIMG dim -> SPIR-V Dim, arrayed, coordinate count
    struct DimInfo {
        uint32_t dim, arrayed, coords;
    };
    DimInfo d{};
    switch (in.dim) {
    case 1:
        d = {1 /* 2D */, 0, 2};
        break;
    case 2:
        d = {2 /* 3D */, 0, 3};
        break;
    case 5:
        d = {1 /* 2D */, 1, 3};
        break;
    default:
        return std::unexpected(std::string(n) + ": only 2D, 3D and 2D array (dim " +
                               std::to_string(in.dim) + ")");
    }
    if (!lz && !explicit_lod && stage_ != Stage::fragment)
        return std::unexpected("image_sample (implicit LOD) outside a pixel shader");
    if (in.dmask == 0)
        return std::unexpected(std::string(n) + " with dmask 0");
    const auto site = sample_sites_.find(in.offset);
    if (site == sample_sites_.end() || site->second >= kMaxTextureBindings)
        return std::unexpected(std::string(n) + " without a texture binding");
    const uint32_t pair = site->second;
    if (t_sampler_ == 0) {
        if (m_.t_vec4f == 0) {
            m_.t_vec4f = m_.id();
            m_.put_global(OpTypeVector, m_.t_vec4f, {F, 4});
        }
        t_sampler_ = m_.id();
        m_.put_global(26 /* OpTypeSampler */, t_sampler_, {});
    }
    uint32_t& vec = d.coords == 2 ? m_.t_vec2f : m_.t_vec3f;
    if (vec == 0) {
        vec = m_.id();
        m_.put_global(OpTypeVector, vec, {F, d.coords});
    }
    auto& types = image_types_[in.dim]; // {image, sampled image}
    if (types.first == 0) {
        types.first = m_.id();
        m_.put_global(25 /* OpTypeImage */, types.first, {F, d.dim, 0, d.arrayed, 0, 1 /* sampled */, 0});
        types.second = m_.id();
        m_.put_global(27 /* OpTypeSampledImage */, types.second, {types.first});
    }
    if (image_var_[pair] != 0 && image_dim_[pair] != in.dim)
        return std::unexpected(std::string(n) + ": one texture pair sampled with two dims");
    if (image_var_[pair] == 0) {
        image_var_[pair] = m_.global_var(0 /* UniformConstant */, types.first);
        image_dim_[pair] = in.dim;
        sampler_var_[pair] = m_.global_var(0, t_sampler_);
        put(m_.decorations, OpDecorate, {image_var_[pair], 34 /* DescriptorSet */, 0});
        put(m_.decorations, OpDecorate, {image_var_[pair], 33 /* Binding */, 2 * pair});
        put(m_.decorations, OpDecorate, {sampler_var_[pair], 34, 0});
        put(m_.decorations, OpDecorate, {sampler_var_[pair], 33, 2 * pair + 1});
        interface_.push_back(image_var_[pair]);
        interface_.push_back(sampler_var_[pair]);
    }
    const uint32_t img = load(types.first, image_var_[pair]), smp = load(t_sampler_, sampler_var_[pair]);
    const uint32_t si = m_.id();
    put(cur(), 86 /* OpSampledImage */, {types.second, si, img, smp});
    // 2D array: the slice is the third address VGPR, a float; Vulkan and D3D both take the layer
    // as clamp(round to nearest even(slice), 0, layers - 1). 3D: s, t, r normalized.
    // image_sample_l: the LOD follows the coordinates.
    const uint32_t coord = m_.id();
    auto address = [&](unsigned k) {
        return as_f(load(m_.t_u32, vgpr(mimg_address(in, k))));
    };
    std::vector<uint32_t> cc{vec, coord};
    for (unsigned k = 0; k < d.coords; ++k)
        cc.push_back(address(k));
    cur().push_back((static_cast<uint32_t>(cc.size() + 1) << 16) | 80 /* OpCompositeConstruct */);
    cur().insert(cur().end(), cc.begin(), cc.end());
    const uint32_t texel = m_.id();
    if (lz || explicit_lod)
        put(cur(), 88 /* OpImageSampleExplicitLod */,
            {m_.t_vec4f, texel, si, coord, 2 /* Lod */, lz ? m_.f32(0) : address(d.coords)});
    else
        put(cur(), 87 /* OpImageSampleImplicitLod */, {m_.t_vec4f, texel, si, coord});
    const uint32_t active = exec_bit();
    unsigned dst = 0;
    for (unsigned k = 0; k < 4; ++k) {
        if (!((in.dmask >> k) & 1))
            continue;
        const uint32_t c = m_.id();
        put(cur(), OpCompositeExtract, {F, c, texel, k});
        vwrite(static_cast<uint16_t>(in.vdata + dst++), as_u(c), active);
    }
    return {};
}

// buffer_load/store_dword[x2..x4] through a V# (AMD RDNA2 ISA guide, table 37): linear
// addressing base + soffset + index * stride + offset (idxen: index VGPR, offen: offset VGPR);
// range check by OOB_SELECT (table 35): out of range reads 0 and drops writes. A swizzled V#
// (swizzle enable) is treated as out of range (not supported: reads 0, documented).
namespace {
struct BufFormat {
    uint8_t id, channels, bits, nfmt; // nfmt: 0 UNORM, 1 SNORM, 2 USCALED, 3 SSCALED, 4 UINT,
                                      // 5 SINT, 6 FLOAT
};
constexpr BufFormat kBufFormats[] = {
#include "buf_formats.inc"
};
const BufFormat* buf_format(unsigned id) {
    for (const auto& f : kBufFormats)
        if (f.id == id)
            return &f;
    return nullptr;
}
} // namespace

// The address of a MUBUF / MTBUF access and whether it is out of range (V#: AMD RDNA2 ISA guide,
// table 37; OOB_SELECT, table 35); `payload` the element bytes (u32 value id).
Translator::BufferAccess Translator::buffer_access(const Inst& in, uint32_t payload) {
    const uint32_t T = m_.t_u32, B = m_.t_bool, U64 = m_.t_u64;
    const uint16_t r = static_cast<uint16_t>(in.srsrc * 4);
    const uint32_t d0 = load(T, sgpr(r)), d1 = load(T, sgpr(static_cast<uint16_t>(r + 1))),
                   records = load(T, sgpr(static_cast<uint16_t>(r + 2))),
                   d3 = load(T, sgpr(static_cast<uint16_t>(r + 3)));
    const uint32_t base = addr64(d0, op2(T, OpBitwiseAnd, d1, m_.u32(0xffff)));
    const uint32_t stride =
        op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, d1, m_.u32(16)), m_.u32(0x3fff));
    const uint32_t swizzled =
        op2(B, OpINotEqual, op2(T, OpShiftRightLogical, d1, m_.u32(31)), m_.u32(0));
    const uint32_t oob =
        op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, d3, m_.u32(28)), m_.u32(3));
    const uint32_t soff = in.soffset == op::kNull ? m_.u32(0) : sread(in.soffset);
    const uint32_t index = in.idxen ? load(T, vgpr(in.vaddr)) : m_.u32(0);
    const uint32_t voff =
        in.offen ? load(T, vgpr(static_cast<uint16_t>(in.vaddr + (in.idxen ? 1 : 0)))) : m_.u32(0);
    const uint32_t offset = op2(T, OpIAdd, voff, m_.u32(static_cast<uint32_t>(in.mem_offset)));
    auto is = [&](uint32_t v) {
        return op2(B, OpIEqual, oob, m_.u32(v));
    };
    const uint32_t idx_out = op2(B, OpUGreaterThanEqual, index, records);
    const uint32_t raw3 =
        select(B, op2(B, OpINotEqual, stride, m_.u32(0)), idx_out,
               op2(B, OpUGreaterThan, op2(T, OpIAdd, offset, payload), records));
    uint32_t out = select(
        B, is(0), op2(B, OpLogicalOr, idx_out, op2(B, OpUGreaterThanEqual, offset, stride)),
        select(B, is(1), idx_out, select(B, is(2), op2(B, OpIEqual, records, m_.u32(0)), raw3)));
    out = op2(B, OpLogicalOr, out, swizzled);
    const uint32_t at =
        op2(U64, OpIAdd, op2(U64, OpIAdd, base, op1(U64, OpUConvert, soff)),
            op2(U64, OpIAdd,
                op2(U64, OpIMul, op1(U64, OpUConvert, index), op1(U64, OpUConvert, stride)),
                op1(U64, OpUConvert, offset)));
    return {at, out, d3};
}

// buffer_load_format_* / buffer_store_format_*: the element format is the V#'s (dword 3 bits
// 18:12, gfx10 FORMAT), known only when the program runs. A constant table gives each format id
// its channels, bits and numeric format (buf_formats.inc; other ids: loads read 0, stores write
// nothing); components are decoded as the typed load does (interp.cpp tbuffer_load), the
// conversion picked at run time. Stores: 32-bit components as they are, 16_FLOAT to nearest
// even, 8 / 16-bit UNORM clamped and rounded half up (as the interpreter); other formats write
// nothing (the interpreter refuses them).
std::expected<void, std::string> Translator::emit_buffer_format(const Inst& in, std::string_view n) {
    const uint32_t T = m_.t_u32, B = m_.t_bool, U64 = m_.t_u64, F = m_.t_f32;
    const bool st = n.starts_with("buffer_store");
    const unsigned count = n.ends_with("xyzw") ? 4u : n.ends_with("xyz") ? 3u : n.ends_with("xy") ? 2u : 1u;
    if (buf_table_ == 0) { // 128 entries: channels | bits << 4 | nfmt << 12 | 1 << 16 (valid)
        const uint32_t arr = m_.id();
        m_.put_global(OpTypeArray, arr, {T, m_.u32(128)});
        std::vector<uint32_t> ops{arr, 0};
        for (uint32_t id = 0; id < 128; ++id) {
            const BufFormat* f = buf_format(id);
            ops.push_back(m_.u32(f ? f->channels | (uint32_t{f->bits} << 4) | (uint32_t{f->nfmt} << 12) | (1u << 16) : 0));
        }
        const uint32_t init = m_.id();
        ops[1] = init;
        m_.globals.push_back((static_cast<uint32_t>(ops.size() + 1) << 16) | 44 /* OpConstantComposite */);
        m_.globals.insert(m_.globals.end(), ops.begin(), ops.end());
        const uint32_t pt = m_.ptr(6 /* Private */, arr);
        buf_table_ = m_.id();
        m_.globals.push_back((5u << 16) | OpVariable);
        m_.globals.insert(m_.globals.end(), {pt, buf_table_, 6u, init});
        interface_.push_back(buf_table_);
    }
    auto field = [&](uint32_t v, unsigned lo, unsigned bits) {
        return op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, v, m_.u32(lo)), m_.u32((1u << bits) - 1));
    };
    // The V#'s format first (dword 3 of the descriptor).
    const uint32_t d3v = load(T, sgpr(static_cast<uint16_t>(in.srsrc * 4 + 3)));
    const uint32_t fmt_id = field(d3v, 12, 7);
    const uint32_t pe = m_.id();
    put(cur(), OpAccessChain, {m_.ptr(6, T), pe, buf_table_, fmt_id});
    const uint32_t info = load(T, pe);
    const uint32_t valid = op2(B, OpINotEqual, field(info, 16, 1), m_.u32(0));
    const uint32_t channels = field(info, 0, 4), bits = field(info, 4, 8), nfmt = field(info, 12, 3);
    const uint32_t width = op2(T, OpShiftRightLogical, bits, m_.u32(3));
    const auto [at, out, d3] = buffer_access(in, op2(T, OpIMul, channels, width));
    (void)d3;
    const uint32_t active = exec_bit();
    auto is_nfmt = [&](uint32_t v) { return op2(B, OpIEqual, nfmt, m_.u32(v)); };
    const uint32_t integer = op2(B, OpLogicalOr, is_nfmt(4), is_nfmt(5));
    if (st) {
        const uint32_t storable = op2(B, OpLogicalOr, op2(B, OpIEqual, bits, m_.u32(32)),
                                      op2(B, OpLogicalOr, op2(B, OpLogicalAnd, op2(B, OpIEqual, bits, m_.u32(16)), is_nfmt(6)),
                                          is_nfmt(0)));
        const uint32_t go = op2(B, OpLogicalAnd, op2(B, OpLogicalAnd, active, op1(B, OpLogicalNot, out)),
                                op2(B, OpLogicalAnd, valid, storable));
        if_then(go, [&] {
            for (unsigned k = 0; k < count; ++k) {
                if_then(op2(B, OpULessThan, m_.u32(k), channels), [&] {
                    const uint32_t x = load(T, vgpr(static_cast<uint16_t>(in.vdata + k)));
                    // UNORM: clamp(x, 0, 1) * max rounded half up (NMin / NMax: NaN -> 0)
                    const uint32_t maxv = op1(F, OpConvertUToF,
                                              op2(T, OpISub, op2(T, OpShiftLeftLogical, m_.u32(1), op2(T, OpBitwiseAnd, bits, m_.u32(31))), m_.u32(1)));
                    const uint32_t cl = glsl(F, kGlslFMin, {glsl(F, kGlslFMax, {as_f(x), m_.f32(0)}), m_.f32(0x3f800000)});
                    const uint32_t un = op1(T, OpConvertFToU,
                                            glsl(F, 8 /* Floor */, {op2(F, OpFAdd, op2(F, OpFMul, cl, maxv), m_.f32(0x3f000000))}));
                    const uint32_t raw = select(T, is_nfmt(0), un,
                                                select(T, op2(B, OpIEqual, bits, m_.u32(16)), f16_rne(as_f(x)), x));
                    const uint32_t base = op2(U64, OpIAdd, at, op1(U64, OpUConvert, op2(T, OpIMul, m_.u32(k), width)));
                    for (unsigned b = 0; b < 4; ++b)
                        if_then(op2(B, OpULessThan, m_.u32(b), width), [&] {
                            mem_store8(op2(U64, OpIAdd, base, m_.u64(b)), op2(T, OpShiftRightLogical, raw, m_.u32(8 * b)));
                        });
                });
            }
        });
        return {};
    }
    for (unsigned k = 0; k < count; ++k) // out of range / unknown format: 0
        vwrite(static_cast<uint16_t>(in.vdata + k), m_.u32(0), active);
    if_then(op2(B, OpLogicalAnd, op2(B, OpLogicalAnd, active, op1(B, OpLogicalNot, out)), valid), [&] {
        uint32_t comp[4];
        for (unsigned k = 0; k < 4; ++k) {
            store(tmp_, k == 3 ? select(T, integer, m_.u32(1), m_.u32(0x3f800000)) : m_.u32(0));
            if_then(op2(B, OpULessThan, m_.u32(k), channels), [&] {
                // little-endian bytes of the component (any alignment)
                store(tmp_, m_.u32(0));
                const uint32_t base = op2(U64, OpIAdd, at, op1(U64, OpUConvert, op2(T, OpIMul, m_.u32(k), width)));
                for (unsigned b = 0; b < 4; ++b)
                    if_then(op2(B, OpULessThan, m_.u32(b), width), [&] {
                        const uint32_t byte = mem_load8(op2(U64, OpIAdd, base, m_.u64(b)));
                        store(tmp_, op2(T, OpBitwiseOr, load(T, tmp_), op2(T, OpShiftLeftLogical, byte, m_.u32(8 * b))));
                    });
                const uint32_t x = load(T, tmp_);
                const uint32_t up = op2(T, OpISub, m_.u32(32), bits); // 0 for 32-bit components
                const uint32_t sx = op2(T, OpShiftRightArithmetic, op2(T, OpShiftLeftLogical, x, up), up);
                // x * (1 / (2^bits - 1)) with the reciprocal rounded to f32 (as the typed load)
                auto recip = [&](bool sgn) {
                    const float r8 = static_cast<float>(1.0 / (sgn ? 127.0 : 255.0)),
                                r16 = static_cast<float>(1.0 / (sgn ? 32767.0 : 65535.0));
                    return select(F, op2(B, OpIEqual, bits, m_.u32(8)), m_.f32(std::bit_cast<uint32_t>(r8)),
                                  m_.f32(std::bit_cast<uint32_t>(r16)));
                };
                const uint32_t unorm = as_u(op2(F, OpFMul, op1(F, OpConvertUToF, x), recip(false)));
                const uint32_t snorm = as_u(glsl(F, kGlslFMax, {op2(F, OpFMul, op1(F, OpConvertSToF, sx), recip(true)),
                                                                m_.f32(0xbf800000)}));
                const uint32_t fl = select(T, op2(B, OpIEqual, bits, m_.u32(16)), f16_to_f32(x), x);
                uint32_t v = fl; // 6 FLOAT
                v = select(T, is_nfmt(5), sx, v);
                v = select(T, is_nfmt(4), x, v);
                v = select(T, is_nfmt(3), as_u(op1(F, OpConvertSToF, sx)), v);
                v = select(T, is_nfmt(2), as_u(op1(F, OpConvertUToF, x)), v);
                v = select(T, is_nfmt(1), snorm, v);
                v = select(T, is_nfmt(0), unorm, v);
                store(tmp_, v);
            });
            comp[k] = load(T, tmp_);
        }
        // dst_sel (V# dword 3 bits 11:0): 0 -> 0, 1 -> 1, 4..7 -> X..W
        const uint32_t one = select(T, integer, m_.u32(1), m_.u32(0x3f800000));
        for (unsigned k = 0; k < count; ++k) {
            const uint32_t sel = field(d3v, 3 * k, 3);
            uint32_t r = select(T, op2(B, OpIEqual, sel, m_.u32(1)), one, m_.u32(0));
            for (unsigned c = 0; c < 4; ++c)
                r = select(T, op2(B, OpIEqual, sel, m_.u32(4 + c)), comp[c], r);
            store(vgpr(static_cast<uint16_t>(in.vdata + k)), r);
        }
    });
    return {};
}

std::expected<void, std::string> Translator::emit_buffer(const Inst& in, std::string_view n) {
    const uint32_t T = m_.t_u32, B = m_.t_bool, U64 = m_.t_u64;
    const bool typed = in.format == Format::mtbuf;
    const bool st = !typed && n.starts_with("buffer_store");
    const std::string_view suffix = typed ? std::string_view() : n.substr(st ? 18 : 17);
    const unsigned count =
        typed ? (n.ends_with("xyzw") ? 4u : n.ends_with("xyz") ? 3u : n.ends_with("xy") ? 2u : 1u)
              : (suffix.empty() ? 1 : static_cast<unsigned>(suffix[1] - '0'));
    const BufFormat* fmt = typed ? buf_format(in.dim) : nullptr;
    if (typed && fmt == nullptr)
        return std::unexpected("tbuffer_load with an unsupported BUF_FMT id " +
                               std::to_string(in.dim));
    const unsigned payload = typed ? fmt->channels * (fmt->bits / 8) : 4 * count;
    const auto [at, out, d3] = buffer_access(in, m_.u32(payload));
    const uint32_t active = exec_bit();
    if (!st)
        for (unsigned k = 0; k < count; ++k) // out of range: 0 (written below only when inside)
            vwrite(static_cast<uint16_t>(in.vdata + k), m_.u32(0),
                   op2(B, OpLogicalAnd, active, out));
    if (typed) {
        // Components as the reference interpreter (interp.cpp tbuffer_load): bytes assembled
        // little-endian (any alignment), converted by nfmt, defaults 0 / 0 / 0 / 1, then dst_sel.
        const bool integer = fmt->nfmt == 4 || fmt->nfmt == 5;
        const uint32_t F = m_.t_f32;
        const unsigned width = fmt->bits / 8, bits = fmt->bits;
        if_then(op2(B, OpLogicalAnd, active, op1(B, OpLogicalNot, out)), [&] {
            uint32_t comp[4];
            for (unsigned k = 0; k < 4; ++k)
                comp[k] = k == 3 ? (integer ? m_.u32(1) : m_.u32(0x3f800000)) : m_.u32(0);
            for (unsigned k = 0; k < fmt->channels; ++k) {
                uint32_t x = m_.u32(0);
                for (unsigned b = 0; b < width; ++b) {
                    const uint32_t byte =
                        mem_load8(op2(U64, OpIAdd, at, m_.u64(uint64_t{k} * width + b)));
                    x = op2(T, OpBitwiseOr, x,
                            b == 0 ? byte : op2(T, OpShiftLeftLogical, byte, m_.u32(8 * b)));
                }
                const uint32_t sx =
                    bits == 32 ? x
                               : op2(T, OpShiftRightArithmetic,
                                     op2(T, OpShiftLeftLogical, x, m_.u32(32 - bits)),
                                     m_.u32(32 - bits));
                uint32_t v;
                switch (fmt->nfmt) {
                case 0:
                    // x * (1 / (2^bits - 1)) with the reciprocal rounded to f32: a division
                    // would leave the GPU's rounding unspecified (within 1 ulp of x / max)
                    v = as_u(op2(F, OpFMul, op1(F, OpConvertUToF, x),
                                 m_.f32(std::bit_cast<uint32_t>(
                                     static_cast<float>(1.0 / double((1ull << bits) - 1))))));
                    break;
                case 1:
                    v = as_u(glsl(F, kGlslFMax,
                                  {op2(F, OpFMul, op1(F, OpConvertSToF, sx),
                                       m_.f32(std::bit_cast<uint32_t>(static_cast<float>(
                                           1.0 / double((1ull << (bits - 1)) - 1))))),
                                   m_.f32(0xbf800000)}));
                    break;
                case 2:
                    v = as_u(op1(F, OpConvertUToF, x));
                    break;
                case 3:
                    v = as_u(op1(F, OpConvertSToF, sx));
                    break;
                case 4:
                    v = x;
                    break;
                case 5:
                    v = sx;
                    break;
                default: { // FLOAT
                    if (bits == 16) {
                        if (m_.t_vec2f == 0) {
                            m_.t_vec2f = m_.id();
                            m_.put_global(OpTypeVector, m_.t_vec2f, {F, 2});
                        }
                        const uint32_t pair = glsl(m_.t_vec2f, 62 /* UnpackHalf2x16 */, {x});
                        const uint32_t c0 = m_.id();
                        put(cur(), OpCompositeExtract, {F, c0, pair, 0u});
                        v = as_u(c0);
                    } else {
                        v = x;
                    }
                }
                }
                comp[k] = v;
            }
            // dst_sel (V# dword 3 bits 11:0): 0 -> 0, 1 -> 1, 4..7 -> X..W
            const uint32_t one = integer ? m_.u32(1) : m_.u32(0x3f800000);
            for (unsigned k = 0; k < count; ++k) {
                const uint32_t sel = op2(T, OpBitwiseAnd,
                                         op2(T, OpShiftRightLogical, d3, m_.u32(3 * k)), m_.u32(7));
                uint32_t r = m_.u32(0);
                r = select(T, op2(B, OpIEqual, sel, m_.u32(1)), one, r);
                for (unsigned c = 0; c < 4; ++c)
                    r = select(T, op2(B, OpIEqual, sel, m_.u32(4 + c)), comp[c], r);
                store(vgpr(static_cast<uint16_t>(in.vdata + k)), r);
            }
        });
        return {};
    }
    if_then(op2(B, OpLogicalAnd, active, op1(B, OpLogicalNot, out)), [&] {
        for (unsigned k = 0; k < count; ++k) {
            const uint32_t ak = op2(U64, OpIAdd, at, m_.u64(4ull * k));
            if (st)
                mem_store(ak, load(T, vgpr(static_cast<uint16_t>(in.vdata + k))));
            else
                store(vgpr(static_cast<uint16_t>(in.vdata + k)), mem_load(ak));
        }
    });
    return {};
}

// ---- graphics stages ------------------------------------------------------------------------

// v_interp pairs: every p1 (D, I, attr.c) must be followed, before D is used otherwise, by a
// p2 (D, J, attr.c) with I / J the center barycentric VGPRs; the pair then reads the input at
// location attr, component c, interpolated by Vulkan (perspective, center). v_interp_mov with
// P0 reads a flat input. Anything else is refused (named).
std::expected<void, std::string> Translator::check_interpolation() {
    auto uses = [](const Inst& in, uint16_t vgpr) {
        const uint16_t code = static_cast<uint16_t>(256 + vgpr);
        // v_interp_mov's VSRC field selects P10 / P20 / P0 (0..2): it is no VGPR. It was read as
        // one, so a flat read between a p1 and its p2 refused valid programs (the title's
        // f39fabe063eda276, boot s14: p1 v2; v_interp_mov v3, p0, ...; p2 v2).
        if (in.format == Format::vintrp && in.opcode == 2)
            return in.dst == code;
        return in.src[0] == code || in.src[1] == code || in.src[2] == code || in.dst == code ||
               (in.format != Format::vintrp && (in.vaddr == vgpr || in.vdata == vgpr)) ||
               (in.format == Format::mimg && in.nsa_dwords != 0 &&
                std::find(in.nsa, in.nsa + 4 * in.nsa_dwords, vgpr) != in.nsa + 4 * in.nsa_dwords);
    };
    for (size_t i = 0; i < prog_.size(); ++i) {
        const Inst& p1 = prog_[i];
        if (p1.format != Format::vintrp || p1.opcode != 0)
            continue;
        if (p1.src[0] != 256 + opt_.bary_i)
            return std::unexpected(
                "v_interp_p1 with a barycentric other than the center I VGPR (offset " +
                std::to_string(p1.offset) + ")");
        const uint16_t d = static_cast<uint16_t>(p1.dst - 256);
        bool paired = false;
        for (size_t k = i + 1; k < prog_.size() && !paired; ++k) {
            const Inst& q = prog_[k];
            if (q.format == Format::vintrp && q.opcode == 1 && q.dst == p1.dst) {
                if (q.simm16 != p1.simm16 || q.src[0] != 256 + opt_.bary_j)
                    return std::unexpected("v_interp_p2 not matching its p1 (offset " +
                                           std::to_string(q.offset) + ")");
                paired = true;
            } else if (uses(q, d) ||
                       (q.format == Format::sopp && q.name &&
                        std::string_view(q.name).find("branch") != std::string_view::npos)) {
                return std::unexpected("v_interp_p1 result used before its p2 (offset " +
                                       std::to_string(q.offset) + ")");
            }
        }
        if (!paired)
            return std::unexpected("v_interp_p1 without its p2 (offset " +
                                   std::to_string(p1.offset) + ")");
        interp_p1_.insert(i);
    }
    // Attributes read both flat (v_interp_mov P0) and interpolated (p2): flat reads go to a copy.
    uint32_t smooth = 0, flat = 0;
    for (const Inst& in : prog_)
        if (in.format == Format::vintrp && in.opcode != 0)
            (in.opcode == 2 ? flat : smooth) |= 1u << ((static_cast<uint32_t>(in.simm16) >> 2) & 31);
    mixed_ = smooth & flat;
    if ((mixed_ & ~0xffffu) != 0)
        return std::unexpected("attribute 16 or above read both flat and interpolated");
    return {};
}

std::expected<void, std::string> Translator::emit_interp(const Inst& in, size_t index) {
    const uint32_t T = m_.t_u32, F = m_.t_f32;
    if (stage_ != Stage::fragment)
        return std::unexpected("v_interp outside a pixel shader");
    const uint32_t attr = static_cast<uint32_t>(in.simm16) >> 2,
                   chan = static_cast<uint32_t>(in.simm16) & 3;
    const bool mov = in.opcode == 2;
    if (in.opcode == 0) { // p1: the pair is read at its p2 (check_interpolation)
        if (!interp_p1_.contains(index))
            return std::unexpected("unpaired v_interp_p1");
        return {};
    }
    if (mov && ((in.src[0] - 256) & 3) != 2)
        return std::unexpected("v_interp_mov_f32 of P10 / P20 not supported (only P0: flat)");
    // A flat read of an attribute also read interpolated uses its copy at location 16 + attr.
    const bool copy = mov && ((mixed_ >> attr) & 1);
    const uint32_t loc = copy ? 16 + attr : attr;
    (mov ? io_.flat : io_.smooth) |= 1u << loc;
    if (copy)
        io_.flat_copies |= 1u << attr;
    if (m_.t_vec4f == 0) {
        m_.t_vec4f = m_.id();
        m_.put_global(OpTypeVector, m_.t_vec4f, {F, 4});
    }
    auto& v = inputs_[loc];
    if (v == 0)
        v = stage_var(1 /* Input */, m_.t_vec4f, loc, mov);
    const uint32_t p = m_.id();
    put(cur(), OpAccessChain, {m_.ptr(1, F), p, v, m_.u32(chan)});
    vwrite(static_cast<uint16_t>(in.dst - 256), as_u(load(F, p)), exec_bit());
    (void)T;
    return {};
}

// exp: VS POS0 -> Position, PARAMn -> Output location n; PS MRTn -> color location n, MRTZ (x)
// -> FragDepth, NULL; compr: each source holds two f16. Channels written per enable bit, only
// by lanes with their EXEC bit set (others keep the previous value). A PS export with DONE and
// VM discards the lanes whose EXEC bit is clear (at s_endpgm). Other targets are refused.
std::expected<void, std::string> Translator::emit_export(const Inst& in) {
    const uint32_t T = m_.t_u32, F = m_.t_f32, B = m_.t_bool;
    const unsigned target = in.opcode, en = in.dmask;
    const bool compr = in.slc, done = in.glc, vm = in.dlc;
    if (m_.t_vec4f == 0) {
        m_.t_vec4f = m_.id();
        m_.put_global(OpTypeVector, m_.t_vec4f, {F, 4});
    }
    const uint16_t src[4] = {in.src[0], in.src[1], in.src[2], in.sdata};
    uint32_t ch[4] = {0, 0, 0, 0};
    if (compr) {
        if (m_.t_vec2f == 0) {
            m_.t_vec2f = m_.id();
            m_.put_global(OpTypeVector, m_.t_vec2f, {F, 2});
        }
        for (unsigned k = 0; k < 2; ++k) {
            const uint32_t pair = glsl(m_.t_vec2f, 62 /* UnpackHalf2x16 */, {vread(src[k])});
            for (unsigned h = 0; h < 2; ++h) {
                const uint32_t c = m_.id();
                put(cur(), OpCompositeExtract, {F, c, pair, h});
                ch[2 * k + h] = c;
            }
        }
    } else {
        for (unsigned k = 0; k < 4; ++k)
            ch[k] = ((en >> k) & 1) ? as_f(vread(src[k])) : 0;
    }
    const uint32_t active = exec_bit();
    auto write_vec4 = [&](uint32_t var) {
        const uint32_t old = load(m_.t_vec4f, var);
        uint32_t v = old;
        for (unsigned k = 0; k < 4; ++k) {
            if (!((en >> k) & 1))
                continue;
            const uint32_t prev = m_.id();
            put(cur(), OpCompositeExtract, {F, prev, old, k});
            const uint32_t nv = m_.id();
            put(cur(), 82 /* OpCompositeInsert */,
                {m_.t_vec4f, nv, select(F, active, ch[k], prev), v, k});
            v = nv;
        }
        store(var, v);
    };
    if (stage_ == Stage::vertex) {
        if (target == 12) {
            if (position_ == 0) {
                position_ = m_.global_var(3 /* Output */, m_.t_vec4f);
                put(m_.decorations, OpDecorate, {position_, kBuiltIn, 0 /* Position */});
                interface_.push_back(position_);
            }
            io_.position = true;
            write_vec4(position_);
            return {};
        }
        if (target >= 32 && target < 64) {
            const uint32_t loc = target - 32;
            auto& v = outputs_[loc];
            if (v == 0)
                v = stage_var(3, m_.t_vec4f, loc, false);
            io_.params |= 1u << loc;
            write_vec4(v);
            if (loc < 16 && ((opt_.param_copies >> loc) & 1)) {
                auto& c = outputs_[16 + loc];
                if (c == 0)
                    c = stage_var(3, m_.t_vec4f, 16 + loc, false);
                io_.params |= 1u << (16 + loc);
                write_vec4(c);
            }
            return {};
        }
        return std::unexpected("vertex export target " + std::to_string(target) + " not supported");
    }
    if (stage_ != Stage::fragment)
        return std::unexpected("exp in a compute program");
    if (target < 8) {
        auto& v = outputs_[target];
        if (v == 0)
            v = stage_var(3, m_.t_vec4f, target, false);
        io_.colors |= 1u << target;
        write_vec4(v);
    } else if (target == 8) {
        if (compr || (en & ~1u))
            return std::unexpected(
                "MRTZ export of stencil / sample mask / compressed depth not supported");
        if ((en & 1) != 0) {
            if (depth_ == 0) {
                depth_ = m_.global_var(3, F);
                put(m_.decorations, OpDecorate, {depth_, kBuiltIn, 22 /* FragDepth */});
                interface_.push_back(depth_);
            }
            io_.depth = true;
            store(depth_, select(F, active, ch[0], load(F, depth_)));
        }
    } else if (target != 9) {
        return std::unexpected("pixel export target " + std::to_string(target) + " not supported");
    }
    if (done && vm) {
        io_.kills = true;
        store(kill_, op2(B, OpLogicalOr, load(B, kill_), op1(B, OpLogicalNot, active)));
    }
    (void)T;
    return {};
}

// v_fma_mix_f32 / v_fma_mixlo_f16 / v_fma_mixhi_f16 (VOP3P, gfx10): D = fma(a, b, c) where each
// source is a 32-bit float (op_sel_hi bit clear) or a half of the register read as f16 (op_sel_hi
// set; op_sel picks the half, 0 low and 1 high), after abs (neg_hi) and neg. mix_f32 writes the
// f32 result; mixlo / mixhi write it as f16 (round to nearest even) into the low / high half,
// keeping the other half. clamp limits the result to [0, 1]. An inline float constant read as
// f16 would need its f16 encoding: refused unless it is the integer 0.
std::expected<void, std::string> Translator::emit_fma_mix(const Inst& in, std::string_view n,
                                                          uint16_t vd,
                                                          std::array<uint32_t, 3> raw) {
    const uint32_t T = m_.t_u32, F = m_.t_f32;
    if (m_.t_vec2f == 0) {
        m_.t_vec2f = m_.id();
        m_.put_global(OpTypeVector, m_.t_vec2f, {F, 2});
    }
    uint32_t v[3];
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t f;
        if ((in.opsel_hi >> i) & 1) {
            if (in.src[i] >= 240 && in.src[i] <= 248)
                return std::unexpected("v_fma_mix with an inline float constant read as f16");
            const uint32_t half =
                ((in.opsel >> i) & 1) ? op2(T, OpShiftRightLogical, raw[i], m_.u32(16))
                                      : op2(T, OpBitwiseAnd, raw[i], m_.u32(0xffff));
            const uint32_t pair = glsl(m_.t_vec2f, 62 /* UnpackHalf2x16 */, {half});
            f = m_.id();
            put(cur(), OpCompositeExtract, {F, f, pair, 0u});
        } else {
            f = as_f(raw[i]);
        }
        if ((in.neg_hi >> i) & 1)
            f = glsl(F, 4 /* FAbs */, {f});
        if ((in.neg >> i) & 1)
            f = op1(F, OpFNegate, f);
        v[i] = f;
    }
    uint32_t r = glsl(F, kGlslFma, {v[0], v[1], v[2]});
    if (in.clamp)
        r = glsl(F, kGlslFClamp, {r, m_.f32(0x00000000), m_.f32(0x3f800000)});
    uint32_t out;
    if (n == "v_fma_mix_f32") {
        out = as_u(r);
    } else {
        const uint32_t h = f16_rne(r);
        const uint32_t old = load(T, vgpr(vd));
        out = n == "v_fma_mixlo_f16"
                  ? op2(T, OpBitwiseOr, op2(T, OpBitwiseAnd, old, m_.u32(0xffff0000)), h)
                  : op2(T, OpBitwiseOr, op2(T, OpBitwiseAnd, old, m_.u32(0xffff)),
                        op2(T, OpShiftLeftLogical, h, m_.u32(16)));
    }
    vwrite(vd, out, exec_bit());
    return {};
}

std::expected<void, std::string> Translator::emit_valu(const Inst& in, std::string_view n) {
    const uint32_t T = m_.t_u32, B = m_.t_bool, F = m_.t_f32;
    if (n == "v_readfirstlane_b32" || n == "v_readlane_b32") {
        // lane: the first active one (wave-wide EXEC) or src1; then the value of that lane, from
        // the half that holds it (wave64)
        uint32_t lane_id = 0;
        if (n == "v_readlane_b32") {
            lane_id = op2(T, OpBitwiseAnd, sread(in.src[1]), m_.u32(w64_ ? 63 : 31));
        } else {
            const uint32_t lo = load(T, sgpr(op::kExecLo));
            const uint32_t first_lo = glsl(T, kGlslFindLsb, {lo});
            if (w64_) {
                const uint32_t hi = load(T, sgpr(op::kExecHi));
                const uint32_t first_hi = op2(T, OpIAdd, glsl(T, kGlslFindLsb, {hi}), m_.u32(32));
                lane_id =
                    select(T, op2(B, OpINotEqual, lo, m_.u32(0)), first_lo,
                           select(T, op2(B, OpINotEqual, hi, m_.u32(0)), first_hi, m_.u32(0)));
            } else {
                lane_id = select(T, op2(B, OpIEqual, lo, m_.u32(0)), m_.u32(0), first_lo);
            }
        }
        const uint32_t inv = op2(T, OpBitwiseAnd, lane_id, m_.u32(31));
        auto shuffled = [&](unsigned h) {
            half_ = h;
            const uint32_t v = vread(in.src[0]);
            half_ = 0;
            const uint32_t r = m_.id();
            put(cur(), OpGroupNonUniformShuffle, {T, r, m_.u32(kScopeSubgroup), v, inv});
            return r;
        };
        uint32_t r = shuffled(0);
        if (w64_)
            r = select(T, op2(B, OpULessThan, lane_id, m_.u32(32)), r, shuffled(1));
        swrite(static_cast<uint16_t>(in.dst - op::kVgpr), r);
        return {};
    }
    if (n == "v_cmp_class_f32" || n == "v_cmp_class_f16" || n == "v_cmpx_class_f32" ||
        n == "v_cmpx_class_f16") { // bit class(S0) of S1 (f16: the low half of S0)
        const bool h = n.ends_with("f16");
        uint32_t x = vread(in.src[0]);
        if (in.format == Format::vop3) { // abs / neg act on the sign bit
            const uint32_t sb = m_.u32(h ? 0x8000u : 0x80000000u);
            if (in.abs & 1)
                x = op2(T, OpBitwiseAnd, x, op1(T, OpNot, sb));
            if (in.neg & 1)
                x = op2(T, OpBitwiseXor, x, sb);
        }
        const uint32_t cls = h ? fp_class(op2(T, OpBitwiseAnd, x, m_.u32(0xffff)), 5, 10) : fp_class(x, 8, 23);
        const uint32_t c = bit_of(vread(in.src[1]), cls);
        const uint32_t mask = ballot(op2(B, OpLogicalAnd, c, exec_bit()));
        if (n.starts_with("v_cmpx"))
            store(sgpr(mask_half(op::kExecLo)), mask);
        else
            mask_write(in.format == Format::vop3 ? in.dst : op::kVccLo, mask);
        return {};
    }
    if (n == "v_writelane_b32") { // VGPR[lane S1] = S0, whatever EXEC
        if (in.dst < op::kVgpr)
            return std::unexpected("v_writelane_b32 destination");
        const uint32_t sel = op2(T, OpBitwiseAnd, sread(in.src[1]), m_.u32(w64_ ? 63 : 31));
        const uint32_t me = op2(T, OpIAdd, lane(), m_.u32(32 * half_));
        const uint32_t v = vgpr(static_cast<uint16_t>(in.dst - op::kVgpr));
        store(v, select(T, op2(B, OpIEqual, me, sel), sread(in.src[0]), load(T, v)));
        return {};
    }
    if (n == "v_swap_b32") { // vdst <-> src0 (VGPRs), active lanes
        if (in.dst < op::kVgpr || in.src[0] < op::kVgpr || in.sdwa)
            return std::unexpected("v_swap_b32 operands");
        const uint16_t a = static_cast<uint16_t>(in.dst - op::kVgpr), b = static_cast<uint16_t>(in.src[0] - op::kVgpr);
        const uint32_t va = load(T, vgpr(a)), vb = load(T, vgpr(b)), act = exec_bit();
        vwrite(a, vb, act);
        vwrite(b, va, act);
        return {};
    }
    Cmp cmp{};
    if (parse_cmp(n, &cmp)) {
        const uint32_t a = vop3_fsrc(in, 0, vread(in.src[0])),
                       b = vop3_fsrc(in, 1, vread(in.src[1]));
        static constexpr uint16_t kU[6] = {OpULessThan,    OpIEqual,    OpULessThanEqual,
                                           OpUGreaterThan, OpINotEqual, OpUGreaterThanEqual};
        static constexpr uint16_t kS[6] = {OpSLessThan,    OpIEqual,    OpSLessThanEqual,
                                           OpSGreaterThan, OpINotEqual, OpSGreaterThanEqual};
        static constexpr uint16_t kF[6] = {OpFOrdLessThan,      OpFOrdEqual,
                                           OpFOrdLessThanEqual, OpFOrdGreaterThan,
                                           OpFOrdNotEqual,      OpFOrdGreaterThanEqual};
        uint32_t c;
        if (cmp.type == 2 && cmp.rel >= 6) {
            const uint32_t na = op1(B, 156 /* OpIsNan */, as_f(a)),
                           nb = op1(B, 156 /* OpIsNan */, as_f(b));
            const uint32_t any = op2(B, OpLogicalOr, na, nb);
            c = cmp.rel == 7 ? any : op1(B, OpLogicalNot, any);
        } else {
            c = cmp.type == 2 ? op2(B, kF[cmp.rel], as_f(a), as_f(b))
                              : op2(B, (cmp.type == 0 ? kU : kS)[cmp.rel], a, b);
            if (cmp.negated)
                c = op1(B, OpLogicalNot, c);
        }
        const uint32_t mask = ballot(op2(B, OpLogicalAnd, c, exec_bit()));
        if (cmp.x)
            store(sgpr(mask_half(op::kExecLo)), mask); // (half-absent: EXEC_HI stays 0)
        else
            mask_write(in.format == Format::vop3 ? in.dst : op::kVccLo, mask);
        return {};
    }
    const uint32_t active = exec_bit();
    if (n == "v_add_co_u32" || n == "v_add_co_ci_u32") {
        const uint32_t a = vread(in.src[0]), b = vread(in.src[1]);
        uint32_t r =
            op2(m_.t_u64, OpIAdd, op1(m_.t_u64, OpUConvert, a), op1(m_.t_u64, OpUConvert, b));
        if (n == "v_add_co_ci_u32") {
            const uint32_t mask = mask_read(in.format == Format::vop3 ? in.src[2] : op::kVccLo);
            r = op2(
                m_.t_u64, OpIAdd, r,
                op1(m_.t_u64, OpUConvert, select(T, bit_of(mask, lane()), m_.u32(1), m_.u32(0))));
        }
        const uint32_t carry =
            op2(B, OpINotEqual, op2(m_.t_u64, OpShiftRightLogical, r, m_.u64(32)), m_.u64(0));
        const uint32_t cmask = ballot(op2(B, OpLogicalAnd, carry, active));
        vwrite(static_cast<uint16_t>(in.dst - op::kVgpr), op1(T, OpUConvert, r), active);
        mask_write(in.format == Format::vop3 ? in.sdst : op::kVccLo, cmask);
        return {};
    }
    if (in.dst < op::kVgpr)
        return std::unexpected(std::string("VALU destination is not a VGPR: ") + in.name);
    const uint16_t vd = static_cast<uint16_t>(in.dst - op::kVgpr);
    if (n == "v_lshrrev_b64" || n == "v_lshlrev_b64") { // D.u64 = S1.u64 >> (S0 & 63) (lshl: <<)
        const uint32_t U64 = m_.t_u64;
        uint32_t lo, hi;
        if (in.src[1] >= op::kVgpr) {
            lo = vread(in.src[1]);
            hi = vread(static_cast<uint16_t>(in.src[1] + 1));
        } else if (in.src[1] < 106) {
            lo = sread(in.src[1]);
            hi = sread(static_cast<uint16_t>(in.src[1] + 1));
        } else if (in.src[1] >= 240 && in.src[1] <= 248) {
            return std::unexpected("v_lshrrev_b64 with a 64-bit float inline constant");
        } else if (in.src[1] == op::kLiteral) { // 32-bit literal, zero-extended (llvm-mc encodes
            lo = m_.u32(in.literal);            // 0xffffffff as a literal, -1 inline)
            hi = m_.u32(0);
        } else { // inline integer: sign-extended
            lo = sread(in.src[1]);
            hi = op2(T, OpShiftRightArithmetic, lo, m_.u32(31));
        }
        const uint32_t v = op2(U64, n == "v_lshlrev_b64" ? OpShiftLeftLogical : OpShiftRightLogical, addr64(lo, hi),
                               op1(U64, OpUConvert, op2(T, OpBitwiseAnd, vread(in.src[0]), m_.u32(63))));
        vwrite(vd, op1(T, OpUConvert, v), active);
        vwrite(static_cast<uint16_t>(vd + 1),
               op1(T, OpUConvert, op2(U64, OpShiftRightLogical, v, m_.u64(32))), active);
        return {};
    }
    const uint32_t x = sdwa_src(in, 0, vread(in.src[0]));
    const uint32_t y = in.format == Format::vop1 ? 0 : sdwa_src(in, 1, vread(in.src[1]));
    const uint32_t z = in.format == Format::vop3 || in.format == Format::vop3p ? vread(in.src[2]) : 0;
    if (in.format == Format::vop3p) {
        if (n != "v_fma_mix_f32" && n != "v_fma_mixlo_f16" && n != "v_fma_mixhi_f16")
            return std::unexpected(std::string("unsupported VOP3P instruction ") + in.name);
        return emit_fma_mix(in, n, vd, {x, y, z});
    }
    auto fx = [&] {
        return as_f(vop3_fsrc(in, 0, x));
    };
    auto fy = [&] {
        return as_f(vop3_fsrc(in, 1, y));
    };
    auto fz = [&] {
        return as_f(vop3_fsrc(in, 2, z));
    };
    auto fres = [&](uint32_t f) {
        return as_u(vop3_fdst(in, f));
    };
    auto m31 = [&](uint32_t v) {
        return op2(T, OpBitwiseAnd, v, m_.u32(31));
    };
    auto u24 = [&](uint32_t v) {
        return op2(T, OpBitwiseAnd, v, m_.u32(0xffffff));
    };
    uint32_t r = 0;
    if (n == "v_mov_b32")
        r = x;
    else if (n == "v_bfrev_b32")
        r = op1(T, 204 /* OpBitReverse */, x);
    else if (n == "v_not_b32")
        r = op1(T, OpNot, x);
    else if (n == "v_cvt_f32_u32")
        r = fres(op1(F, OpConvertUToF, x));
    else if (n == "v_cvt_f32_i32")
        r = fres(op1(F, OpConvertSToF, x));
    else if (n == "v_cvt_u32_f32" || n == "v_cvt_i32_f32") {
        const uint32_t f = fx();
        const bool sgn = n == "v_cvt_i32_f32";
        const uint32_t conv = op1(T, sgn ? OpConvertFToS : OpConvertFToU, f);
        const uint32_t hi =
            op2(B, OpFOrdGreaterThanEqual, f, m_.f32(sgn ? 0x4f000000 : 0x4f800000)); // 2^31 / 2^32
        const uint32_t lo =
            op2(B, OpFOrdLessThanEqual, f, m_.f32(sgn ? 0xcf000000 : 0)); // -2^31 / 0
        r = select(T, hi, m_.u32(sgn ? 0x7fffffff : 0xffffffffu),
                   select(T, lo, m_.u32(sgn ? 0x80000000u : 0), conv));
        r = select(T, op1(B, OpIsNan, f), m_.u32(0), r);
    } else if (n == "v_add_nc_u32")
        r = op2(T, OpIAdd, x, y);
    else if (n == "v_sub_nc_u32")
        r = op2(T, OpISub, x, y);
    else if (n == "v_subrev_nc_u32")
        r = op2(T, OpISub, y, x);
    else if (n == "v_and_b32")
        r = op2(T, OpBitwiseAnd, x, y);
    else if (n == "v_or_b32")
        r = op2(T, OpBitwiseOr, x, y);
    else if (n == "v_xor_b32")
        r = op2(T, OpBitwiseXor, x, y);
    else if (n == "v_lshlrev_b32")
        r = op2(T, OpShiftLeftLogical, y, m31(x));
    else if (n == "v_lshrrev_b32")
        r = op2(T, OpShiftRightLogical, y, m31(x));
    else if (n == "v_ashrrev_i32")
        r = op2(T, OpShiftRightArithmetic, y, m31(x));
    else if (n == "v_add_f32")
        r = fres(op2(F, OpFAdd, fx(), fy()));
    else if (n == "v_sub_f32")
        r = fres(op2(F, OpFSub, fx(), fy()));
    else if (n == "v_subrev_f32")
        r = fres(op2(F, OpFSub, fy(), fx()));
    else if (n == "v_mul_f32")
        r = fres(op2(F, OpFMul, fx(), fy()));
    else if (n == "v_cvt_pkrtz_f16_f32") {
        if (in.clamp || in.omod)
            return std::unexpected("v_cvt_pkrtz_f16_f32 with clamp / omod not supported");
        r = op2(T, OpBitwiseOr, f16_rtz(fx()),
                op2(T, OpShiftLeftLogical, f16_rtz(fy()), m_.u32(16)));
    } else if (n == "v_min_f32")
        r = fres(glsl(F, kGlslFMin, {fx(), fy()}));
    else if (n == "v_max_f32")
        r = fres(glsl(F, kGlslFMax, {fx(), fy()}));
    else if (n == "v_min_u32")
        r = select(T, op2(B, OpULessThan, x, y), x, y);
    else if (n == "v_max_u32")
        r = select(T, op2(B, OpUGreaterThan, x, y), x, y);
    else if (n == "v_min_i32")
        r = select(T, op2(B, OpSLessThan, x, y), x, y);
    else if (n == "v_max_i32")
        r = select(T, op2(B, OpSGreaterThan, x, y), x, y);
    else if (n == "v_mul_u32_u24")
        r = op2(T, OpIMul, u24(x), u24(y));
    else if (n == "v_cndmask_b32") {
        const uint32_t mask = mask_read(in.format == Format::vop3 ? in.src[2] : op::kVccLo);
        r = select(T, bit_of(mask, lane()), y, x);
    } else if (n == "v_fmac_f32")
        r = fres(glsl(F, kGlslFma, {fx(), fy(), as_f(load(T, vgpr(vd)))}));
    else if (n == "v_fma_f32")
        r = fres(glsl(F, kGlslFma, {fx(), fy(), fz()}));
    else if (n == "v_fmamk_f32") // D = S0 * K + S1
        r = fres(glsl(F, kGlslFma, {fx(), m_.f32(in.literal), fy()}));
    else if (n == "v_fmaak_f32") // D = S0 * S1 + K
        r = fres(glsl(F, kGlslFma, {fx(), fy(), m_.f32(in.literal)}));
    else if (n == "v_rcp_f32" || n == "v_sqrt_f32" || n == "v_rsq_f32" || n == "v_exp_f32" || n == "v_log_f32" ||
             n == "v_fract_f32" || n == "v_sin_f32" || n == "v_cos_f32")
        r = fres(transcendental(n, fx()));
    else if (n == "v_max3_f32")
        r = fres(glsl(F, kGlslFMax, {glsl(F, kGlslFMax, {fx(), fy()}), fz()}));
    else if (n == "v_min3_f32")
        r = fres(glsl(F, kGlslFMin, {glsl(F, kGlslFMin, {fx(), fy()}), fz()}));
    else if (n == "v_med3_f32")
        r = fres(glsl(F, kGlslFMax, {glsl(F, kGlslFMin, {fx(), fy()}),
                                     glsl(F, kGlslFMin, {glsl(F, kGlslFMax, {fx(), fy()}), fz()})}));
    else if (n == "v_bfi_b32")
        r = op2(T, OpBitwiseOr, op2(T, OpBitwiseAnd, x, y), op2(T, OpBitwiseAnd, op1(T, OpNot, x), z));
    else if (n.starts_with("v_cvt_f32_ubyte") && n.size() == 16 && n[15] >= '0' && n[15] <= '3')
        r = fres(op1(F, OpConvertUToF,
                     op2(T, OpBitwiseAnd,
                         op2(T, OpShiftRightLogical, x, m_.u32(8u * static_cast<uint32_t>(n[15] - '0'))),
                         m_.u32(0xff))));
    else if (n == "v_lshl_add_u32")
        r = op2(T, OpIAdd, op2(T, OpShiftLeftLogical, x, m31(y)), z);
    else if (n == "v_add3_u32")
        r = op2(T, OpIAdd, op2(T, OpIAdd, x, y), z);
    else if (n == "v_mul_lo_u32")
        r = op2(T, OpIMul, x, y);
    else if (n == "v_mad_u32_u24")
        r = op2(T, OpIAdd, op2(T, OpIMul, u24(x), u24(y)), z);
    else if (n == "v_bfe_u32") {
        const uint32_t w = m31(z);
        const uint32_t mask =
            op2(T, OpISub, op2(T, OpShiftLeftLogical, m_.u32(1), w), m_.u32(1)); // w < 32
        r = op2(T, OpBitwiseAnd, op2(T, OpShiftRightLogical, x, m31(y)), mask);
    } else if (n == "v_and_or_b32")
        r = op2(T, OpBitwiseOr, op2(T, OpBitwiseAnd, x, y), z);
    else if (n == "v_lshl_or_b32")
        r = op2(T, OpBitwiseOr, op2(T, OpShiftLeftLogical, x, m31(y)), z);
    else if (n == "v_mul_hi_u32" || n == "v_mul_hi_i32") {
        const uint16_t ext = n == "v_mul_hi_u32" ? OpUConvert : 114 /* OpSConvert */;
        r = split64(op2(m_.t_u64, OpIMul, op1(m_.t_u64, ext, x), op1(m_.t_u64, ext, y))).second;
    } else if (n == "v_mad_u32_u16") { // op_sel bits 0 / 1: the high half of S0 / S1
        auto half16 = [&](uint32_t v, unsigned k) {
            return (in.opsel >> k) & 1 ? op2(T, OpShiftRightLogical, v, m_.u32(16))
                                       : op2(T, OpBitwiseAnd, v, m_.u32(0xffff));
        };
        r = op2(T, OpIAdd, op2(T, OpIMul, half16(x, 0), half16(y, 1)), z);
    } else if (n == "v_add_lshl_u32")
        r = op2(T, OpShiftLeftLogical, op2(T, OpIAdd, x, y), m31(z));
    else if (n == "v_or3_b32")
        r = op2(T, OpBitwiseOr, op2(T, OpBitwiseOr, x, y), z);
    else if (n == "v_xor3_b32")
        r = op2(T, OpBitwiseXor, op2(T, OpBitwiseXor, x, y), z);
    else if (n == "v_med3_i32" || n == "v_med3_u32" || n == "v_max3_i32" || n == "v_max3_u32" ||
             n == "v_min3_i32" || n == "v_min3_u32") {
        const bool sgn = n.ends_with("i32");
        auto mn = [&](uint32_t a, uint32_t b) {
            return select(T, op2(B, sgn ? OpSLessThan : OpULessThan, a, b), a, b);
        };
        auto mx = [&](uint32_t a, uint32_t b) {
            return select(T, op2(B, sgn ? OpSGreaterThan : OpUGreaterThan, a, b), a, b);
        };
        r = n.starts_with("v_med3") ? mx(mn(x, y), mn(mx(x, y), z))
            : n.starts_with("v_max3") ? mx(mx(x, y), z)
                                      : mn(mn(x, y), z);
    } else if (n == "v_trunc_f32" || n == "v_ceil_f32" || n == "v_floor_f32" || n == "v_rndne_f32")
        r = fres(glsl(F, n == "v_trunc_f32" ? 3 : n == "v_ceil_f32" ? 9 : n == "v_floor_f32" ? 8 : 2 /* RoundEven */,
                      {fx()}));
    else if (n == "v_ffbl_b32")
        r = glsl(T, kGlslFindLsb, {x}); // -1 for 0
    else if (n == "v_ffbh_u32") // leading zeros: 31 - FindUMsb; -1 for 0
        r = select(T, op2(B, OpIEqual, x, m_.u32(0)), m_.u32(0xffffffffu),
                   op2(T, OpISub, m_.u32(31), glsl(T, 75 /* FindUMsb */, {x})));
    else if (n == "v_ffbh_i32") // bits equal to the sign after it: 30 - FindSMsb; -1 for 0 / -1
        r = select(T, op2(B, OpLogicalOr, op2(B, OpIEqual, x, m_.u32(0)), op2(B, OpIEqual, x, m_.u32(~0u))),
                   m_.u32(0xffffffffu), op2(T, OpISub, m_.u32(30), glsl(T, 74 /* FindSMsb */, {x})));
    else if (n == "v_cvt_f32_f16") { // VOP3 op_sel bit 0: the high half; abs / neg on the f16
        uint32_t h = in.format == Format::vop3 && (in.opsel & 1) ? op2(T, OpShiftRightLogical, x, m_.u32(16)) : x;
        if (in.format == Format::vop3) {
            if (in.abs & 1)
                h = op2(T, OpBitwiseAnd, h, m_.u32(~0x8000u));
            if (in.neg & 1)
                h = op2(T, OpBitwiseXor, h, m_.u32(0x8000));
        }
        r = fres(as_f(f16_to_f32(op2(T, OpBitwiseAnd, h, m_.u32(0xffff)))));
    } else if (n == "v_mul_legacy_f32") { // DX9: 0 times anything (inf, NaN) is +0
        const uint32_t a = fx(), b = fy();
        const uint32_t zero = op2(B, OpLogicalOr, op2(B, OpFOrdEqual, a, m_.f32(0)), op2(B, OpFOrdEqual, b, m_.f32(0)));
        r = fres(select(F, zero, m_.f32(0), op2(F, OpFMul, a, b)));
    } else if (n == "v_mbcnt_lo_u32_b32" || n == "v_mbcnt_hi_u32_b32") {
        // bits of S0 below this lane: lo covers lanes 0..31 of the thread mask, hi 32..63
        const uint32_t me = op2(T, OpIAdd, lane(), m_.u32(32 * half_));
        const bool lo = n == "v_mbcnt_lo_u32_b32";
        const uint32_t pos = lo ? me : op2(T, OpISub, me, m_.u32(32)); // bit position in the half
        const uint32_t below = op2(T, OpISub, op2(T, OpShiftLeftLogical, m_.u32(1), m31(pos)), m_.u32(1));
        // lo: lanes >= 32 count all 32 bits; hi: lanes < 32 count none (lane 32: none)
        const uint32_t full = lo ? op2(B, OpUGreaterThanEqual, me, m_.u32(32)) : m_.boolean(false);
        const uint32_t none = lo ? m_.boolean(false) : op2(B, OpULessThan, me, m_.u32(32));
        const uint32_t mask = select(T, full, m_.u32(~0u), select(T, none, m_.u32(0), below));
        r = op2(T, OpIAdd, op1(T, 205 /* OpBitCount */, op2(T, OpBitwiseAnd, x, mask)), y);
    } else
        return std::unexpected(std::string("not supported by the translator: ") + in.name);
    if (in.sdwa && in.dst_sel < 6)
        r = sdwa_dst(in, load(T, vgpr(vd)), r);
    vwrite(vd, r, active);
    return {};
}

} // namespace

namespace {
unsigned sgpr_width(const char* name) {
    if (name == nullptr)
        return 1;
    const std::string_view n(name);
    if (n.find("x16") != n.npos)
        return 16;
    if (n.find("x8") != n.npos)
        return 8;
    if (n.find("x4") != n.npos)
        return 4;
    if (n.find("x2") != n.npos || n.find("64") != n.npos)
        return 2;
    return 1;
}
bool is_branch(const Inst& in) {
    return in.format == Format::sopp && in.name != nullptr &&
           (std::string_view(in.name).find("branch") != std::string_view::npos ||
            std::string_view(in.name).find("setpc") != std::string_view::npos);
}
} // namespace

uint32_t user_sgpr_reads(std::span<const Inst> program) {
    constexpr uint16_t kM0 = 124;
    auto is_mov = [](const Inst& in) {
        return in.format == Format::sop1 && in.name != nullptr && std::string_view(in.name) == "s_mov_b32";
    };
    // Instructions whose SGPR read only feeds M0: "s_mov_b32 m0, sA", and "s_mov_b32 sA, sB"
    // when sA is read nowhere else than by such a move.
    std::vector<bool> m0_feed(program.size(), false);
    for (size_t i = 0; i < program.size(); ++i) {
        const Inst& in = program[i];
        if (!is_mov(in) || in.dst != kM0 || in.src[0] >= 32)
            continue;
        m0_feed[i] = true;
        const uint16_t a = in.src[0];
        // The copy "s_mov_b32 sA, sB" before it, in straight-line code: its value must reach no
        // other reader before sA is written again (a later read of a new sA value is not one).
        auto writes = [](const Inst& in, uint16_t r) {
            if (in.format == Format::smem)
                return r >= in.sdata && r < in.sdata + sgpr_width(in.name);
            return in.format != Format::sopc && in.format != Format::sopp && in.dst == r;
        };
        auto reads = [](const Inst& in, uint16_t r) {
            if (in.format == Format::smem)
                return r == in.sbase || r == in.sbase + 1 || in.soffset == r;
            if (in.format == Format::vintrp || in.format == Format::exp || in.format == Format::sopp)
                return false;
            return in.src[0] == r || in.src[1] == r || in.src[2] == r;
        };
        for (size_t k = i; k-- > 0;) {
            const Inst& p = program[k];
            if (is_branch(p))
                break;
            if (!(is_mov(p) && p.dst == a)) {
                if (writes(p, a))
                    break;
                continue;
            }
            bool other_reader = false, reached = false;
            for (size_t j = k + 1; j < program.size() && !other_reader; ++j) {
                if (j == i) {
                    reached = true;
                    break;
                }
                if (reads(program[j], a))
                    other_reader = true;
                else if (writes(program[j], a))
                    break;
            }
            if (reached && !other_reader && p.src[0] < 32)
                m0_feed[k] = true;
            break;
        }
    }
    // Basic blocks: a write also shields the reads after it in its own block (a block starts at a
    // branch target and after a branch), e.g. a T# loaded into user-SGPR numbers and sampled in the
    // same block after an earlier branch (the title's PS a2f907d8: s[8:15]). Without static targets
    // (s_setpc / s_swappc / s_cbranch_join) only the straight-line prefix shields.
    std::vector<uint32_t> starts;
    bool indirect = false;
    for (const Inst& in : program) {
        if (in.name == nullptr)
            continue;
        const std::string_view n = in.name;
        if (n.starts_with("s_setpc") || n.starts_with("s_swappc") || n == "s_cbranch_join")
            indirect = true;
        if (in.format == Format::sopp && (n == "s_branch" || n.starts_with("s_cbranch_"))) {
            starts.push_back(static_cast<uint32_t>(static_cast<int64_t>(in.offset) + 4 + int64_t{in.simm16} * 4));
            starts.push_back(in.offset + in.dwords * 4u);
        }
    }
    std::sort(starts.begin(), starts.end());
    uint32_t written = 0, local = 0, read = 0;
    bool straight = true;
    auto rd = [&](unsigned reg, unsigned n) {
        for (unsigned k = 0; k < n; ++k)
            if (reg + k < 32 && ((written | local) >> (reg + k) & 1) == 0)
                read |= 1u << (reg + k);
    };
    auto wr = [&](unsigned reg, unsigned n) {
        for (unsigned k = 0; k < n; ++k)
            if (reg + k < 32) {
                if (straight)
                    written |= 1u << (reg + k);
                if (!indirect)
                    local |= 1u << (reg + k);
            }
    };
    for (size_t i = 0; i < program.size(); ++i) {
        const Inst& in = program[i];
        if (in.name != nullptr && std::string_view(in.name) == "s_code_end")
            break;
        if (std::binary_search(starts.begin(), starts.end(), in.offset))
            local = 0;
        const unsigned w = sgpr_width(in.name);
        switch (in.format) {
        case Format::smem:
            rd(in.sbase, 2);
            if (in.soffset < 32)
                rd(in.soffset, 1);
            wr(in.sdata, w);
            break;
        case Format::mubuf:
        case Format::mtbuf:
            rd(in.srsrc * 4u, 4);
            if (in.soffset < 32)
                rd(in.soffset, 1);
            break;
        case Format::mimg:
            rd(in.srsrc * 4u, 8);
            // The S# only for sampling / gathers: image_load / image_store / image_atomic_* have
            // no sampler (their SSAMP field is 0, which would read as s[0:3]).
            if (in.name != nullptr && (std::string_view(in.name).find("sample") != std::string_view::npos ||
                                       std::string_view(in.name).find("gather") != std::string_view::npos))
                rd(in.ssamp * 4u, 4);
            break;
        case Format::ds: // LDS: VGPR addresses and data (M0 is not tracked); no SGPR operand
            break;
        case Format::global:
        case Format::flat:
        case Format::scratch:
            if (in.saddr < 32)
                rd(in.saddr, 2);
            break;
        case Format::vintrp:
        case Format::exp:
        case Format::sopp:
            break;
        case Format::sop1:
        case Format::sop2:
        case Format::sopc:
        case Format::sopk:
            if (!m0_feed[i])
                for (unsigned s = 0; s < (in.format == Format::sop1 ? 1u : 2u); ++s)
                    if (in.src[s] < 32)
                        rd(in.src[s], w);
            if (in.format != Format::sopc && in.dst < 32)
                wr(in.dst, w);
            break;
        default: // VOP*: scalar operands are one dword (64-bit VALU operands two)
            // Unused source fields decode as 0, the code of s0: in src1 / src2 it is not counted
            // (LIMITATION: a real s0 read there is missed; src0 is always a real operand).
            for (unsigned s = 0; s < 3; ++s)
                if (in.src[s] < 32 && (in.src[s] != 0 || s == 0))
                    rd(in.src[s], w == 2 ? 2 : 1);
            if (in.sdst < 32)
                wr(in.sdst, 2);
            if (in.dst < 32)
                wr(in.dst, 1);
            break;
        }
        if (is_branch(in))
            straight = false;
    }
    return read;
}

int prim_mask_sgpr(std::span<const Inst> program) {
    constexpr uint16_t kM0 = 124;
    // Whether `in` may write SGPR r (the classification user_sgpr_reads uses).
    auto writes = [](const Inst& in, unsigned r) {
        const unsigned w = sgpr_width(in.name);
        switch (in.format) {
        case Format::smem:
            return r >= in.sdata && r < in.sdata + w;
        case Format::sop1:
        case Format::sop2:
        case Format::sopk:
            return r >= in.dst && r < in.dst + w;
        case Format::sopc:
        case Format::sopp:
        case Format::vintrp:
        case Format::exp:
        case Format::ds:
        case Format::mubuf:
        case Format::mtbuf:
        case Format::mimg:
        case Format::global:
        case Format::flat:
        case Format::scratch:
            return false;
        default:
            return (in.sdst < 106 && (r == in.sdst || r == in.sdst + 1u)) ||
                   (in.dst < 106 && (r == in.dst || r == in.dst + 1u));
        }
    };
    auto written_before = [&](size_t end, unsigned r) {
        for (size_t k = 0; k < end; ++k)
            if (writes(program[k], r))
                return true;
        return false;
    };
    auto is_mov = [](const Inst& in) {
        return in.format == Format::sop1 && in.name != nullptr && std::string_view(in.name) == "s_mov_b32";
    };
    for (size_t i = 0; i < program.size(); ++i) {
        const Inst& in = program[i];
        if (in.format == Format::vintrp || (in.name != nullptr && std::string_view(in.name) == "s_code_end"))
            return -1; // interpolation (or the end) before any M0 setup
        if (!is_mov(in) || in.dst != kM0 || in.src[0] >= 32)
            continue;
        const unsigned a = in.src[0];
        // The last earlier write of sA: none (sA is the entry value), or one copy of an entry
        // value.
        size_t copy = i;
        for (size_t k = i; k-- > 0;)
            if (writes(program[k], a)) {
                copy = k;
                break;
            }
        if (copy == i)
            return static_cast<int>(a);
        const Inst& c = program[copy];
        if (!is_mov(c) || c.src[0] >= 32 || written_before(copy, c.src[0]))
            return -1;
        return c.src[0];
    }
    return -1;
}

std::expected<void, std::string> check_partial_wave64(std::span<const Inst> program) {
    for (const Inst& in : program) {
        if (in.name == nullptr)
            continue;
        const std::string_view n = in.name;
        if (n == "s_code_end")
            break;
        const bool lane_op = n == "v_readlane_b32" || n == "v_writelane_b32";
        const bool constant_low = in.src[1] >= 128 && in.src[1] <= 160; // inline 0..32
        if ((lane_op && !(constant_low && in.src[1] - 128 < 32)) || n.starts_with("s_bcnt") ||
            n.starts_with("s_ff") || n.starts_with("s_flbit") || n.starts_with("v_mbcnt") ||
            n == "ds_permute_b32" || n == "ds_bpermute_b32" || n == "ds_swizzle_b32" ||
            n == "ds_append" || n == "ds_consume" || n.starts_with("ds_gws"))
            return std::unexpected(
                std::string(n) + " at offset " + std::to_string(in.offset) +
                " observes lanes 32..63 or the wave's composition: a wave64 program "
                "cannot run with only 32 lanes present");
    }
    return {};
}

namespace {
std::expected<void, std::string> check_compute(const ComputeOptions& o) {
    const uint64_t threads = uint64_t{o.local_size[0]} * o.local_size[1] * o.local_size[2];
    if (threads == 0 || threads > 1024)
        return std::unexpected("workgroup size must be 1 .. 1024 threads");
    if (o.tg_size_sgpr > 103 || o.tg_size_sgpr < -1)
        return std::unexpected("thread-group information SGPR out of range");
    if (o.lds_bytes > kMaxLdsBytes)
        return std::unexpected("LDS size " + std::to_string(o.lds_bytes) + " bytes: at most " +
                               std::to_string(kMaxLdsBytes));
    return {};
}
} // namespace

std::expected<StageResult, std::string> translate_stage(std::span<const Inst> program,
                                                        const ComputeOptions& given) {
    for (size_t i = 0; i < program.size(); ++i)
        if (program[i].name != nullptr && std::string_view(program[i].name) == "s_code_end") {
            program = program.first(i);
            break;
        }
    // Pixel programs: every SGPR below the primitive mask is a user SGPR (prim_mask_sgpr), at
    // least the caller's count (it does not know each program's count).
    ComputeOptions options = given;
    if (options.stage == Stage::fragment)
        if (const int p = prim_mask_sgpr(program); p > static_cast<int>(options.user_sgprs) && p <= 32)
            options.user_sgprs = static_cast<uint32_t>(p);
    if (options.wave_size != 32 && options.wave_size != 64)
        return std::unexpected("wave size must be 32 or 64");
    if (options.stage == Stage::compute) {
        auto c = check_compute(options);
        if (!c)
            return std::unexpected(c.error());
    } else if (options.wave_size == 64) {
        auto c = check_partial_wave64(program);
        if (!c)
            return std::unexpected(c.error());
    }
    if (options.push_offset + options.user_sgprs > 104)
        return std::unexpected("too many user SGPRs");
    auto textures = find_texture_bindings(program, options.user_sgprs);
    if (!textures)
        return std::unexpected(textures.error());
    Translator t(program, options);
    for (const auto& [offset, index] : textures->sites)
        t.sample_sites_[offset] = index;
    auto words = t.run();
    if (!words)
        return std::unexpected(words.error());
    t.io_.textures = std::move(textures->bindings);
    t.io_.nodes = std::move(textures->nodes);
    t.io_.user_sgpr_reads = user_sgpr_reads(program);
    return StageResult{std::move(*words), t.io_};
}

std::expected<std::vector<uint32_t>, std::string> translate_compute(std::span<const Inst> program,
                                                                    const ComputeOptions& options) {
    // The program ends at its first s_code_end: the title's programs are followed by s_code_end
    // padding and then data that is not code (observed on its compute and graphics programs).
    for (size_t i = 0; i < program.size(); ++i)
        if (program[i].name != nullptr && std::string_view(program[i].name) == "s_code_end") {
            program = program.first(i);
            break;
        }
    if (options.wave_size != 32 && options.wave_size != 64)
        return std::unexpected("wave size must be 32 or 64");
    if (auto c = check_compute(options); !c)
        return std::unexpected(c.error());
    if (options.user_sgprs > 104)
        return std::unexpected("too many user SGPRs");
    return Translator(program, options).run();
}

} // namespace shader::rdna
