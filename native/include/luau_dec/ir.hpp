#pragma once

#include "luau_dec/ast.hpp"
#include "luau_dec/proto.hpp"

#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

namespace luau_dec {

using Reg = uint16_t;

enum class RkKind { R, K, Int, Flt, Nil, Bool };

struct Rk {
    RkKind kind = RkKind::Nil;
    uint32_t u = 0;
    int64_t i = 0;
    double f = 0.0;
    bool b = false;

    static Rk reg(Reg r) { Rk x; x.kind = RkKind::R; x.u = r; return x; }
    static Rk k(uint32_t idx) { Rk x; x.kind = RkKind::K; x.u = idx; return x; }
    static Rk integer(int64_t v) { Rk x; x.kind = RkKind::Int; x.i = v; return x; }
    static Rk flt(double v) { Rk x; x.kind = RkKind::Flt; x.f = v; return x; }
    static Rk nil() { Rk x; x.kind = RkKind::Nil; return x; }
    static Rk boolean(bool v) { Rk x; x.kind = RkKind::Bool; x.b = v; return x; }
};

enum class CmpOp { Eq, Lt, Le };

struct BranchCond {
    bool is_truthy = true;
    Reg truthy_reg = 0;
    CmpOp op = CmpOp::Eq;
    Rk lhs;
    Rk rhs;

    static BranchCond truthy(Reg r) {
        BranchCond c; c.is_truthy = true; c.truthy_reg = r; return c;
    }
    static BranchCond cmp(CmpOp op, Rk l, Rk r) {
        BranchCond c; c.is_truthy = false; c.op = op; c.lhs = l; c.rhs = r; return c;
    }
};

struct Cap {
    enum class Kind { Reg, Val, Up } kind = Kind::Reg;
    uint16_t idx = 0;
};

struct InsMove { Reg a, b; };
struct InsLoadK { Reg a; uint32_t k; };
struct InsLoadImm { Reg a; Rk v; };
struct InsLoadBool { Reg a; bool val; };
struct InsLoadBoolJump { Reg a; bool val; size_t target; };
struct InsLoadNil { Reg a, last; };
struct InsGetUpval { Reg a; uint16_t up; };
struct InsSetUpval { uint16_t up; Rk val; };
struct InsGetGlobal { Reg a; uint32_t k; };
struct InsSetGlobal { Reg a; uint32_t k; };
struct InsGetImport { Reg a; std::vector<uint32_t> path; };
struct InsGetTable { Reg a, t; Rk key; };
struct InsSetTable { Reg t; Rk key; Rk val; };
struct InsNewTable { Reg a; };
struct InsDupTable { Reg a; uint32_t k; };
struct InsSelfOp { Reg a, obj; Rk key; };
struct InsArith { Reg a; BinOp op; Rk l, r; };
struct InsUnary { Reg a; UnOp op; Reg b; };
struct InsConcat { Reg a, b, c; };
struct InsJmp { size_t target; };
struct InsBranch { BranchCond cond; bool negate; size_t target; };
struct InsCall { Reg a, args; std::optional<uint16_t> nargs; std::optional<uint16_t> nret; };
struct InsReturn { Reg a; std::optional<uint16_t> n; };
struct InsForPrep { Reg a; size_t target; Reg init[3]; };
struct InsForLoop { Reg a, var; size_t target; };
struct InsTForCall { Reg a; uint16_t nvars, base, ctl; };
struct InsTForLoop { Reg a, src; size_t target; };
struct InsSetList { Reg a, src; std::optional<uint16_t> n; uint64_t first; };
struct InsClose { Reg a; };
struct InsClosure { Reg a; size_t idx; std::vector<Cap> caps; };
struct InsVarArg { Reg a; std::optional<uint16_t> n; };
struct InsData {};
struct InsUnknown {};

using Ins = std::variant<
    InsUnknown,
    InsData,
    InsMove,
    InsLoadK,
    InsLoadImm,
    InsLoadBool,
    InsLoadBoolJump,
    InsLoadNil,
    InsGetUpval,
    InsSetUpval,
    InsGetGlobal,
    InsSetGlobal,
    InsGetImport,
    InsGetTable,
    InsSetTable,
    InsNewTable,
    InsDupTable,
    InsSelfOp,
    InsArith,
    InsUnary,
    InsConcat,
    InsJmp,
    InsBranch,
    InsCall,
    InsReturn,
    InsForPrep,
    InsForLoop,
    InsTForCall,
    InsTForLoop,
    InsSetList,
    InsClose,
    InsClosure,
    InsVarArg
>;

struct Decoded {
    std::vector<Ins> ins;
    std::vector<size_t> next;
};

// Decode Luau bytecode into version-independent IR.
Decoded decode_luau_ir(const Proto& proto);

} // namespace luau_dec
