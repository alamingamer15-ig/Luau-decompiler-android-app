#include "luau_dec/ir.hpp"
#include "luau_dec/parser.hpp"

#include <limits>

namespace luau_dec {

namespace {

constexpr uint32_t OP_NOP = 0;
constexpr uint32_t OP_BREAK = 1;
constexpr uint32_t OP_LOADNIL = 2;
constexpr uint32_t OP_LOADB = 3;
constexpr uint32_t OP_LOADN = 4;
constexpr uint32_t OP_LOADK = 5;
constexpr uint32_t OP_MOVE = 6;
constexpr uint32_t OP_GETGLOBAL = 7;
constexpr uint32_t OP_SETGLOBAL = 8;
constexpr uint32_t OP_GETUPVAL = 9;
constexpr uint32_t OP_SETUPVAL = 10;
constexpr uint32_t OP_CLOSEUPVALS = 11;
constexpr uint32_t OP_GETIMPORT = 12;
constexpr uint32_t OP_GETTABLE = 13;
constexpr uint32_t OP_SETTABLE = 14;
constexpr uint32_t OP_GETTABLEKS = 15;
constexpr uint32_t OP_SETTABLEKS = 16;
constexpr uint32_t OP_GETTABLEN = 17;
constexpr uint32_t OP_SETTABLEN = 18;
constexpr uint32_t OP_NEWCLOSURE = 19;
constexpr uint32_t OP_NAMECALL = 20;
constexpr uint32_t OP_CALL = 21;
constexpr uint32_t OP_RETURN = 22;
constexpr uint32_t OP_JUMP = 23;
constexpr uint32_t OP_JUMPBACK = 24;
constexpr uint32_t OP_JUMPIF = 25;
constexpr uint32_t OP_JUMPIFNOT = 26;
constexpr uint32_t OP_JUMPIFEQ = 27;
constexpr uint32_t OP_JUMPIFNOTLT = 32;
constexpr uint32_t OP_ADD = 33;
constexpr uint32_t OP_POW = 38;
constexpr uint32_t OP_ADDK = 39;
constexpr uint32_t OP_POWK = 44;
constexpr uint32_t OP_AND = 45;
constexpr uint32_t OP_OR = 46;
constexpr uint32_t OP_ANDK = 47;
constexpr uint32_t OP_ORK = 48;
constexpr uint32_t OP_CONCAT = 49;
constexpr uint32_t OP_NOT = 50;
constexpr uint32_t OP_MINUS = 51;
constexpr uint32_t OP_LENGTH = 52;
constexpr uint32_t OP_NEWTABLE = 53;
constexpr uint32_t OP_DUPTABLE = 54;
constexpr uint32_t OP_SETLIST = 55;
constexpr uint32_t OP_FORNPREP = 56;
constexpr uint32_t OP_FORNLOOP = 57;
constexpr uint32_t OP_FORGLOOP = 58;
constexpr uint32_t OP_FORGPREP_INEXT = 59;
constexpr uint32_t OP_FASTCALL3 = 60;
constexpr uint32_t OP_FORGPREP_NEXT = 61;
constexpr uint32_t OP_NATIVECALL = 62;
constexpr uint32_t OP_GETVARARGS = 63;
constexpr uint32_t OP_DUPCLOSURE = 64;
constexpr uint32_t OP_PREPVARARGS = 65;
constexpr uint32_t OP_LOADKX = 66;
constexpr uint32_t OP_JUMPX = 67;
constexpr uint32_t OP_FASTCALL = 68;
constexpr uint32_t OP_COVERAGE = 69;
constexpr uint32_t OP_CAPTURE = 70;
constexpr uint32_t OP_SUBRK = 71;
constexpr uint32_t OP_DIVRK = 72;
constexpr uint32_t OP_FASTCALL1 = 73;
constexpr uint32_t OP_FASTCALL2 = 74;
constexpr uint32_t OP_FASTCALL2K = 75;
constexpr uint32_t OP_FORGPREP = 76;
constexpr uint32_t OP_JUMPXEQKNIL = 77;
constexpr uint32_t OP_JUMPXEQKB = 78;
constexpr uint32_t OP_JUMPXEQKS = 80;
constexpr uint32_t OP_IDIV = 81;
constexpr uint32_t OP_IDIVK = 82;
constexpr uint32_t OP_GETUDATAKS = 83;
constexpr uint32_t OP_SETUDATAKS = 84;
constexpr uint32_t OP_NAMECALLUDATA = 85;
constexpr uint32_t OP_NEWCLASSMEMBER = 86;
constexpr uint32_t OP_CALLFB = 87;
constexpr uint32_t OP_CMPPROTO = 88;
constexpr uint32_t OP_FASTPCALL = 89;
constexpr uint32_t OP_NEWCLASS = 90;
constexpr uint32_t OP_CONSTRUCT = 91;
constexpr uint32_t OP_FINCONSTRUCT = 92;
constexpr uint32_t OP_GETPRIVATEFIELD = 93;
constexpr uint32_t OP_SETPRIVATEFIELD = 94;

constexpr size_t INVALID_PC = std::numeric_limits<size_t>::max();

BinOp arith_op(uint32_t idx) {
    static constexpr BinOp table[6] = {
        BinOp::Add, BinOp::Sub, BinOp::Mul, BinOp::Div, BinOp::Mod, BinOp::Pow
    };
    return table[idx % 6];
}

std::optional<uint16_t> opt_count(uint32_t v) {
    if (v == 0) return std::nullopt;
    return static_cast<uint16_t>(v - 1);
}

Decoded finish(std::vector<Ins> ins, const std::vector<bool>& data) {
    size_t n = ins.size();
    std::vector<size_t> next(n, n);
    size_t nx = n;
    for (size_t i = n; i-- > 0;) {
        next[i] = nx;
        if (!data[i]) nx = i;
    }
    return Decoded{std::move(ins), std::move(next)};
}

} // namespace

Decoded decode_luau_ir(const Proto& proto) {
    const auto& code = proto.code;
    size_t n = code.size();
    std::vector<Ins> ins(n, InsUnknown{});
    std::vector<bool> data(n, false);

    size_t pc = 0;
    while (pc < n) {
        uint32_t w = code[pc];
        uint32_t op = w & 0xFFu;
        Reg a = static_cast<Reg>((w >> 8) & 0xFFu);
        uint32_t b = (w >> 16) & 0xFFu;
        uint32_t c = (w >> 24) & 0xFFu;
        int32_t d = static_cast<int32_t>(w) >> 16;
        uint32_t aux = (pc + 1 < n) ? code[pc + 1] : 0;

        auto to = [&](int64_t off) -> size_t {
            int64_t t = static_cast<int64_t>(pc) + 1 + off;
            return t < 0 ? INVALID_PC : static_cast<size_t>(t);
        };
        size_t jd = to(d);
        size_t len = luau_has_aux(op) ? 2 : 1;

        if (op == OP_LOADNIL) {
            ins[pc] = InsLoadNil{a, a};
        } else if (op == OP_LOADB && c == 0) {
            ins[pc] = InsLoadBool{a, b != 0};
        } else if (op == OP_LOADB) {
            ins[pc] = InsLoadBoolJump{a, b != 0, to(c)};
        } else if (op == OP_LOADN) {
            ins[pc] = InsLoadImm{a, Rk::integer(d)};
        } else if (op == OP_LOADK) {
            ins[pc] = InsLoadK{a, static_cast<uint16_t>(d)};
        } else if (op == OP_LOADKX) {
            ins[pc] = InsLoadK{a, aux};
        } else if (op == OP_MOVE) {
            ins[pc] = InsMove{a, static_cast<Reg>(b)};
        } else if (op == OP_GETGLOBAL) {
            ins[pc] = InsGetGlobal{a, aux};
        } else if (op == OP_SETGLOBAL) {
            ins[pc] = InsSetGlobal{a, aux};
        } else if (op == OP_GETUPVAL) {
            ins[pc] = InsGetUpval{a, static_cast<uint16_t>(b)};
        } else if (op == OP_SETUPVAL) {
            ins[pc] = InsSetUpval{static_cast<uint16_t>(b), Rk::reg(a)};
        } else if (op == OP_CLOSEUPVALS) {
            ins[pc] = InsClose{a};
        } else if (op == OP_GETIMPORT) {
            uint32_t count = aux >> 30;
            if (count > 3) count = 3;
            uint32_t ids[3] = {(aux >> 20) & 1023u, (aux >> 10) & 1023u, aux & 1023u};
            std::vector<uint32_t> path(ids, ids + count);
            ins[pc] = InsGetImport{a, std::move(path)};
        } else if (op == OP_GETTABLE) {
            ins[pc] = InsGetTable{a, static_cast<Reg>(b), Rk::reg(static_cast<Reg>(c))};
        } else if (op == OP_SETTABLE) {
            ins[pc] = InsSetTable{static_cast<Reg>(b), Rk::reg(static_cast<Reg>(c)), Rk::reg(a)};
        } else if (op == OP_GETTABLEKS) {
            ins[pc] = InsGetTable{a, static_cast<Reg>(b), Rk::k(aux)};
        } else if (op == OP_SETTABLEKS) {
            ins[pc] = InsSetTable{static_cast<Reg>(b), Rk::k(aux), Rk::reg(a)};
        } else if (op == OP_GETUDATAKS) {
            ins[pc] = InsGetTable{a, static_cast<Reg>(b), Rk::k(aux & 0xFFFFu)};
        } else if (op == OP_SETUDATAKS) {
            ins[pc] = InsSetTable{static_cast<Reg>(b), Rk::k(aux & 0xFFFFu), Rk::reg(a)};
        } else if (op == OP_GETTABLEN) {
            ins[pc] = InsGetTable{a, static_cast<Reg>(b), Rk::integer(static_cast<int64_t>(c) + 1)};
        } else if (op == OP_SETTABLEN) {
            ins[pc] = InsSetTable{static_cast<Reg>(b), Rk::integer(static_cast<int64_t>(c) + 1), Rk::reg(a)};
        } else if (op == OP_NEWCLOSURE || op == OP_DUPCLOSURE) {
            size_t idx = INVALID_PC;
            if (op == OP_NEWCLOSURE) {
                idx = static_cast<uint16_t>(d);
            } else {
                uint32_t kid = static_cast<uint16_t>(d);
                if (kid < proto.constants.size()) {
                    if (const auto* cl = std::get_if<ClosureConstant>(&proto.constants[kid].value)) {
                        idx = cl->proto_idx;
                    }
                }
            }
            size_t n_up = (idx < proto.p.size()) ? proto.p[idx].num_upvalues : 0;
            std::vector<Cap> caps;
            caps.reserve(n_up);
            for (size_t k = 0; k < n_up && pc + 1 + k < n; ++k) {
                uint32_t cw = code[pc + 1 + k];
                if ((cw & 0xFFu) != OP_CAPTURE) break;
                uint32_t kind = (cw >> 8) & 0xFFu;
                uint16_t reg = static_cast<uint16_t>((cw >> 16) & 0xFFu);
                Cap cap;
                if (kind == 0) cap = Cap{Cap::Kind::Val, reg};
                else if (kind == 1) cap = Cap{Cap::Kind::Reg, reg};
                else cap = Cap{Cap::Kind::Up, reg};
                caps.push_back(cap);
                len += 1;
            }
            ins[pc] = InsClosure{a, idx, std::move(caps)};
        } else if (op == OP_NAMECALL) {
            ins[pc] = InsSelfOp{a, static_cast<Reg>(b), Rk::k(aux)};
        } else if (op == OP_NAMECALLUDATA) {
            ins[pc] = InsSelfOp{a, static_cast<Reg>(b), Rk::k(aux & 0xFFFFu)};
        } else if (op == OP_CALL || op == OP_CALLFB) {
            ins[pc] = InsCall{a, static_cast<Reg>(a + 1), opt_count(b), opt_count(c)};
        } else if (op == OP_RETURN) {
            ins[pc] = InsReturn{a, opt_count(b)};
        } else if (op == OP_JUMP || op == OP_JUMPBACK) {
            ins[pc] = InsJmp{jd};
        } else if (op == OP_JUMPX) {
            ins[pc] = InsJmp{to(static_cast<int32_t>(w) >> 8)};
        } else if (op == OP_JUMPIF || op == OP_JUMPIFNOT) {
            ins[pc] = InsBranch{BranchCond::truthy(a), op == OP_JUMPIFNOT, jd};
        } else if (op >= OP_JUMPIFEQ && op <= OP_JUMPIFNOTLT) {
            uint32_t k = op - OP_JUMPIFEQ;
            static constexpr CmpOp cops[3] = {CmpOp::Eq, CmpOp::Le, CmpOp::Lt};
            ins[pc] = InsBranch{BranchCond::cmp(cops[k % 3], Rk::reg(a), Rk::reg(static_cast<Reg>(aux))), k >= 3, jd};
        } else if (op >= OP_JUMPXEQKNIL && op <= OP_JUMPXEQKS) {
            Rk rv = Rk::nil();
            if (op == OP_JUMPXEQKB) rv = Rk::boolean((aux & 1u) != 0);
            else if (op != OP_JUMPXEQKNIL) rv = Rk::k(aux & 0xFFFFFFu);
            ins[pc] = InsBranch{BranchCond::cmp(CmpOp::Eq, Rk::reg(a), rv), (aux >> 31) != 0, jd};
        } else if (op >= OP_ADD && op <= OP_POW) {
            ins[pc] = InsArith{a, arith_op(op - OP_ADD), Rk::reg(static_cast<Reg>(b)), Rk::reg(static_cast<Reg>(c))};
        } else if (op >= OP_ADDK && op <= OP_POWK) {
            ins[pc] = InsArith{a, arith_op(op - OP_ADDK), Rk::reg(static_cast<Reg>(b)), Rk::k(c)};
        } else if (op == OP_SUBRK) {
            ins[pc] = InsArith{a, BinOp::Sub, Rk::k(b), Rk::reg(static_cast<Reg>(c))};
        } else if (op == OP_DIVRK) {
            ins[pc] = InsArith{a, BinOp::Div, Rk::k(b), Rk::reg(static_cast<Reg>(c))};
        } else if (op == OP_IDIV) {
            ins[pc] = InsArith{a, BinOp::IDiv, Rk::reg(static_cast<Reg>(b)), Rk::reg(static_cast<Reg>(c))};
        } else if (op == OP_IDIVK) {
            ins[pc] = InsArith{a, BinOp::IDiv, Rk::reg(static_cast<Reg>(b)), Rk::k(c)};
        } else if (op == OP_AND || op == OP_OR) {
            ins[pc] = InsArith{a, op == OP_AND ? BinOp::And : BinOp::Or, Rk::reg(static_cast<Reg>(b)), Rk::reg(static_cast<Reg>(c))};
        } else if (op == OP_ANDK || op == OP_ORK) {
            ins[pc] = InsArith{a, op == OP_ANDK ? BinOp::And : BinOp::Or, Rk::reg(static_cast<Reg>(b)), Rk::k(c)};
        } else if (op == OP_CONCAT) {
            ins[pc] = InsConcat{a, static_cast<Reg>(b), static_cast<Reg>(c)};
        } else if (op == OP_NOT) {
            ins[pc] = InsUnary{a, UnOp::Not, static_cast<Reg>(b)};
        } else if (op == OP_MINUS) {
            ins[pc] = InsUnary{a, UnOp::Neg, static_cast<Reg>(b)};
        } else if (op == OP_LENGTH) {
            ins[pc] = InsUnary{a, UnOp::Len, static_cast<Reg>(b)};
        } else if (op == OP_NEWTABLE) {
            ins[pc] = InsNewTable{a};
        } else if (op == OP_DUPTABLE) {
            ins[pc] = InsDupTable{a, static_cast<uint16_t>(d)};
        } else if (op == OP_SETLIST) {
            ins[pc] = InsSetList{a, static_cast<Reg>(b), opt_count(c), aux};
        } else if (op == OP_FORNPREP) {
            ins[pc] = InsForPrep{a, jd == 0 ? INVALID_PC : jd - 1, {static_cast<Reg>(a + 2), a, static_cast<Reg>(a + 1)}};
        } else if (op == OP_FORNLOOP) {
            ins[pc] = InsForLoop{a, static_cast<Reg>(a + 2), jd};
        } else if (op == OP_FORGPREP || op == OP_FORGPREP_INEXT || op == OP_FORGPREP_NEXT) {
            ins[pc] = InsJmp{jd};
        } else if (op == OP_FORGLOOP) {
            uint16_t nvars = static_cast<uint16_t>(aux & 0xFFu);
            if (nvars < 1) nvars = 1;
            ins[pc] = InsTForCall{a, nvars, 3, 2};
            if (pc + 1 < n) {
                ins[pc + 1] = InsTForLoop{static_cast<Reg>(a + 2), static_cast<Reg>(a + 3), jd};
            }
            pc += 2;
            continue;
        } else if (op == OP_GETVARARGS) {
            ins[pc] = InsVarArg{a, opt_count(b)};
        } else if (op == OP_NEWCLASS) {
            ins[pc] = InsNewTable{a};
        } else if (op == OP_NEWCLASSMEMBER) {
            ins[pc] = InsSetTable{a, Rk::k(aux), Rk::reg(static_cast<Reg>(c))};
        } else if (op == OP_CONSTRUCT) {
            ins[pc] = InsMove{a, static_cast<Reg>(b)};
        } else if (op == OP_GETPRIVATEFIELD) {
            ins[pc] = InsGetTable{a, static_cast<Reg>(b), Rk::k(aux & 0xFFFFFFu)};
        } else if (op == OP_SETPRIVATEFIELD) {
            ins[pc] = InsSetTable{static_cast<Reg>(b), Rk::k(aux & 0xFFFFFFu), Rk::reg(a)};
        } else if (op == OP_NOP || op == OP_BREAK || op == OP_NATIVECALL || op == OP_PREPVARARGS ||
                   op == OP_COVERAGE || op == OP_CAPTURE || op == OP_FASTCALL || op == OP_FASTCALL1 ||
                   op == OP_FASTCALL2 || op == OP_FASTCALL2K || op == OP_FASTCALL3 || op == OP_FASTPCALL ||
                   op == OP_CMPPROTO || op == OP_FINCONSTRUCT) {
            ins[pc] = InsData{};
            data[pc] = true;
        } else {
            ins[pc] = InsUnknown{};
        }

        for (size_t k = pc + 1; k < pc + len && k < n; ++k) {
            ins[k] = InsData{};
            data[k] = true;
        }
        pc += len > 0 ? len : 1;
    }

    return finish(std::move(ins), data);
}

} // namespace luau_dec
