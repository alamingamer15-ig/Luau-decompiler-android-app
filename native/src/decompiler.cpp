#include "luau_dec/decompiler.hpp"
#include "luau_dec/naming.hpp"
#include "luau_dec/ir.hpp"
#include "luau_dec/printer.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace luau_dec {

namespace {

constexpr size_t INVALID_PC = std::numeric_limits<size_t>::max();
constexpr size_t INVALID_BLK = std::numeric_limits<size_t>::max();

// ---------------------------------------------------------------------------
// Utility helpers
// ---------------------------------------------------------------------------

ExprPtr constant_to_expr(const Proto& proto, uint32_t k) {
    if (k >= proto.constants.size()) return Expr::nil();
    const auto& val = proto.constants[k].value;
    if (std::holds_alternative<NilValue>(val)) return Expr::nil();
    if (const auto* b = std::get_if<bool>(&val)) return Expr::boolean(*b);
    if (const auto* i = std::get_if<int64_t>(&val)) return Expr::integer(*i);
    if (const auto* d = std::get_if<double>(&val)) {
        double v = *d;
        // Print exact integer-valued doubles as integers when safe (matches Luau/Lua feel).
        if (v >= -9007199254740992.0 && v <= 9007199254740992.0 &&
            static_cast<double>(static_cast<int64_t>(v)) == v &&
            !(v == 0.0 && std::signbit(v))) {
            return Expr::integer(static_cast<int64_t>(v));
        }
        return Expr::floating(v);
    }
    if (const auto* s = std::get_if<std::string>(&val)) return Expr::str(*s);
    if (std::holds_alternative<TableConstant>(val)) return Expr::table();
    return Expr::nil();
}

ExprPtr import_to_expr(const Proto& proto, const std::vector<uint32_t>& path) {
    if (path.empty()) return Expr::nil();
    ExprPtr e;
    for (size_t i = 0; i < path.size(); ++i) {
        std::string name;
        if (path[i] < proto.constants.size()) {
            if (const auto* s = std::get_if<std::string>(&proto.constants[path[i]].value)) {
                name = *s;
            }
        }
        if (name.empty()) name = "_k" + std::to_string(path[i]);
        if (i == 0) e = Expr::name(name);
        else e = Expr::index(e, Expr::str(name));
    }
    return e;
}

ExprPtr negate_expr(ExprPtr e) {
    if (!e) return Expr::boolean(true);
    if (const auto* b = std::get_if<ExprBinOp>(&e->data)) {
        switch (b->op) {
            case BinOp::Eq: return Expr::binop(BinOp::Ne, b->lhs, b->rhs);
            case BinOp::Ne: return Expr::binop(BinOp::Eq, b->lhs, b->rhs);
            case BinOp::Lt: return Expr::binop(BinOp::Ge, b->lhs, b->rhs);
            case BinOp::Le: return Expr::binop(BinOp::Gt, b->lhs, b->rhs);
            case BinOp::Gt: return Expr::binop(BinOp::Le, b->lhs, b->rhs);
            case BinOp::Ge: return Expr::binop(BinOp::Lt, b->lhs, b->rhs);
            default: break;
        }
    }
    if (const auto* u = std::get_if<ExprUnOp>(&e->data)) {
        if (u->op == UnOp::Not) return u->operand;
    }
    if (std::holds_alternative<ExprTrue>(e->data)) return Expr::boolean(false);
    if (std::holds_alternative<ExprFalse>(e->data)) return Expr::boolean(true);
    if (std::holds_alternative<ExprNil>(e->data)) return Expr::boolean(true);
    return Expr::unop(UnOp::Not, std::move(e));
}

// ---------------------------------------------------------------------------
// CFG / Flow Graph
// ---------------------------------------------------------------------------

enum class TermKind {
    Goto,
    Branch,
    Return,
    ForPrep,
    ForLoop,
    TForCall,
    TForLoop,
    Exit,
};

struct FlowNode {
    size_t start_pc = 0;
    std::vector<size_t> pcs;
    TermKind term = TermKind::Exit;
    std::vector<size_t> succs; // Branch: [then_blk, else_blk]; ForLoop/TForLoop: [loop_body, exit_blk]
    std::vector<size_t> preds;
    std::optional<size_t> term_pc;
    bool reachable = false;
};

struct FlowGraph {
    std::vector<FlowNode> nodes;
    size_t entry = 0;
    std::unordered_map<size_t, size_t> pc_to_blk;

    // Dominators: idom[b] = immediate dominator of b (entry dominates itself)
    std::vector<size_t> idom;
    std::vector<std::set<size_t>> dom;
    bool irreducible = false;

    static FlowGraph build(const Proto& proto, const Decoded& d) {
        FlowGraph g;
        size_t n = d.ins.size();
        if (n == 0) {
            FlowNode empty;
            empty.reachable = true;
            g.nodes.push_back(std::move(empty));
            g.compute_doms();
            return g;
        }

        // 1. Find block leaders
        std::set<size_t> leaders;
        leaders.insert(0);
        for (size_t pc = 0; pc < n; ++pc) {
            const Ins& ins = d.ins[pc];
            if (std::holds_alternative<InsData>(ins)) continue;
            size_t nx = d.next[pc];

            if (const auto* j = std::get_if<InsJmp>(&ins)) {
                if (j->target < n) leaders.insert(j->target);
                if (nx < n) leaders.insert(nx);
            } else if (const auto* br = std::get_if<InsBranch>(&ins)) {
                if (br->target < n) leaders.insert(br->target);
                if (nx < n) leaders.insert(nx);
            } else if (const auto* lbj = std::get_if<InsLoadBoolJump>(&ins)) {
                if (lbj->target < n) leaders.insert(lbj->target);
                if (nx < n) leaders.insert(nx);
            } else if (const auto* fp = std::get_if<InsForPrep>(&ins)) {
                if (fp->target < n) leaders.insert(fp->target);
                if (nx < n) leaders.insert(nx);
            } else if (const auto* fl = std::get_if<InsForLoop>(&ins)) {
                if (fl->target < n) leaders.insert(fl->target);
                if (nx < n) leaders.insert(nx);
            } else if (std::holds_alternative<InsTForCall>(ins)) {
                if (nx < n) leaders.insert(nx);
            } else if (const auto* tfl = std::get_if<InsTForLoop>(&ins)) {
                if (tfl->target < n) leaders.insert(tfl->target);
                if (nx < n) leaders.insert(nx);
            } else if (std::holds_alternative<InsReturn>(ins)) {
                if (nx < n) leaders.insert(nx);
            }
        }

        // Ensure every leader is a non-data pc if possible
        std::vector<size_t> sorted_leaders(leaders.begin(), leaders.end());
        for (size_t i = 0; i < sorted_leaders.size(); ++i) {
            size_t start = sorted_leaders[i];
            size_t end = (i + 1 < sorted_leaders.size()) ? sorted_leaders[i + 1] : n;
            FlowNode node;
            node.start_pc = start;
            for (size_t pc = start; pc < end; ++pc) {
                g.pc_to_blk[pc] = g.nodes.size();
                if (!std::holds_alternative<InsData>(d.ins[pc])) {
                    node.pcs.push_back(pc);
                }
            }
            g.nodes.push_back(std::move(node));
        }

        auto blk_of = [&](size_t pc) -> size_t {
            if (pc >= n) return INVALID_BLK;
            auto it = g.pc_to_blk.find(pc);
            return it == g.pc_to_blk.end() ? INVALID_BLK : it->second;
        };

        auto add_edge = [&](size_t from, size_t to) {
            if (from >= g.nodes.size() || to >= g.nodes.size()) return;
            g.nodes[from].succs.push_back(to);
            g.nodes[to].preds.push_back(from);
        };

        // 2. Wire terminators and edges
        for (size_t b = 0; b < g.nodes.size(); ++b) {
            auto& node = g.nodes[b];
            size_t fall = (b + 1 < g.nodes.size()) ? (b + 1) : INVALID_BLK;
            if (node.pcs.empty()) {
                if (fall != INVALID_BLK) {
                    node.term = TermKind::Goto;
                    add_edge(b, fall);
                } else {
                    node.term = TermKind::Exit;
                }
                continue;
            }
            size_t last_pc = node.pcs.back();
            const Ins& ins = d.ins[last_pc];
            if (const auto* j = std::get_if<InsJmp>(&ins)) {
                node.term = TermKind::Goto;
                node.term_pc = last_pc;
                node.pcs.pop_back();
                add_edge(b, blk_of(j->target));
            } else if (const auto* br = std::get_if<InsBranch>(&ins)) {
                node.term = TermKind::Branch;
                node.term_pc = last_pc;
                node.pcs.pop_back();
                size_t tgt = blk_of(br->target);
                add_edge(b, tgt);  // taken branch (succs[0])
                add_edge(b, fall); // fallthrough (succs[1])
            } else if (const auto* lbj = std::get_if<InsLoadBoolJump>(&ins)) {
                node.term = TermKind::Goto;
                node.term_pc = last_pc;
                // Keep pc in node.pcs? Handle in lifter via term_pc
                node.pcs.pop_back();
                add_edge(b, blk_of(lbj->target));
            } else if (const auto* fp = std::get_if<InsForPrep>(&ins)) {
                node.term = TermKind::ForPrep;
                node.term_pc = last_pc;
                node.pcs.pop_back();
                add_edge(b, blk_of(fp->target));
            } else if (const auto* fl = std::get_if<InsForLoop>(&ins)) {
                node.term = TermKind::ForLoop;
                node.term_pc = last_pc;
                node.pcs.pop_back();
                size_t body = blk_of(fl->target);
                add_edge(b, body); // loop back (succs[0])
                add_edge(b, fall); // exit (succs[1])
            } else if (std::holds_alternative<InsTForCall>(ins)) {
                node.term = TermKind::TForCall;
                node.term_pc = last_pc;
                node.pcs.pop_back();
                add_edge(b, fall);
            } else if (const auto* tfl = std::get_if<InsTForLoop>(&ins)) {
                node.term = TermKind::TForLoop;
                node.term_pc = last_pc;
                node.pcs.pop_back();
                size_t body = blk_of(tfl->target);
                add_edge(b, body); // loop back (succs[0])
                add_edge(b, fall); // exit (succs[1])
            } else if (std::holds_alternative<InsReturn>(ins)) {
                node.term = TermKind::Return;
                node.term_pc = last_pc;
                node.pcs.pop_back();
            } else {
                if (fall != INVALID_BLK) {
                    node.term = TermKind::Goto;
                    add_edge(b, fall);
                } else {
                    node.term = TermKind::Exit;
                }
            }
        }

        // 3. Reachability DFS from entry
        g.entry = 0;
        std::vector<size_t> stack = {g.entry};
        g.nodes[g.entry].reachable = true;
        while (!stack.empty()) {
            size_t u = stack.back();
            stack.pop_back();
            for (size_t v : g.nodes[u].succs) {
                if (v < g.nodes.size() && !g.nodes[v].reachable) {
                    g.nodes[v].reachable = true;
                    stack.push_back(v);
                }
            }
        }

        g.compute_doms();
        (void)proto;
        return g;
    }

    void compute_doms() {
        size_t nb = nodes.size();
        dom.assign(nb, {});
        idom.assign(nb, INVALID_BLK);
        if (nb == 0) return;

        std::set<size_t> all;
        for (size_t b = 0; b < nb; ++b) {
            if (nodes[b].reachable) all.insert(b);
        }
        for (size_t b = 0; b < nb; ++b) {
            if (!nodes[b].reachable) continue;
            dom[b] = (b == entry) ? std::set<size_t>{entry} : all;
        }
        bool changed = true;
        while (changed) {
            changed = false;
            for (size_t b = 0; b < nb; ++b) {
                if (!nodes[b].reachable || b == entry) continue;
                std::set<size_t> new_dom;
                bool first = true;
                for (size_t p : nodes[b].preds) {
                    if (!nodes[p].reachable) continue;
                    if (first) {
                        new_dom = dom[p];
                        first = false;
                    } else {
                        std::set<size_t> inter;
                        std::set_intersection(
                            new_dom.begin(), new_dom.end(),
                            dom[p].begin(), dom[p].end(),
                            std::inserter(inter, inter.begin()));
                        new_dom = std::move(inter);
                    }
                }
                new_dom.insert(b);
                if (new_dom != dom[b]) {
                    dom[b] = std::move(new_dom);
                    changed = true;
                }
            }
        }

        idom[entry] = entry;
        for (size_t b = 0; b < nb; ++b) {
            if (!nodes[b].reachable || b == entry) continue;
            for (size_t d : dom[b]) {
                if (d == b) continue;
                bool is_idom = true;
                for (size_t other : dom[b]) {
                    if (other == b || other == d) continue;
                    if (dom[other].count(d)) {
                        is_idom = false;
                        break;
                    }
                }
                if (is_idom) {
                    idom[b] = d;
                    break;
                }
            }
        }
    }

    bool dominates(size_t a, size_t b) const {
        return b < dom.size() && dom[b].count(a) > 0;
    }

    std::string to_dot() const {
        std::ostringstream out;
        out << "digraph CFG {\n";
        out << "  node [shape=box, fontname=\"monospace\"];\n";
        for (size_t b = 0; b < nodes.size(); ++b) {
            const auto& n = nodes[b];
            if (!n.reachable) continue;
            out << "  b" << b << " [label=\"B" << b << " (pc " << n.start_pc << ")\"];\n";
            for (size_t i = 0; i < n.succs.size(); ++i) {
                size_t s = n.succs[i];
                if (s >= nodes.size()) continue;
                out << "  b" << b << " -> b" << s;
                if (n.term == TermKind::Branch) {
                    out << " [label=\"" << (i == 0 ? "T" : "F") << "\"]";
                } else if (n.term == TermKind::ForLoop || n.term == TermKind::TForLoop) {
                    out << " [label=\"" << (i == 0 ? "loop" : "exit") << "\"]";
                }
                out << ";\n";
            }
        }
        out << "}\n";
        return out.str();
    }
};

// ---------------------------------------------------------------------------
// Register naming & upvalue resolution
// ---------------------------------------------------------------------------

struct DecompContext {
    const Proto& proto;
    std::vector<std::string> upvalue_names;
    std::unordered_map<Reg, std::string> debug_names;
    std::set<std::string> used_names;
    mutable std::unordered_map<Reg, std::string> reg_names_cache;

    void init_reg_names() {
        std::set<std::string> forbidden(upvalue_names.begin(), upvalue_names.end());
        uint32_t max_r = std::max<uint32_t>(proto.maxstacksize, proto.numparams) + 8;
        // Reserve preferred names that do not collide with captured upvalues.
        for (uint32_t r = 0; r <= max_r; ++r) {
            auto it = debug_names.find(static_cast<Reg>(r));
            if (it != debug_names.end() && is_lua_ident(it->second) && !forbidden.count(it->second)) {
                reg_names_cache[static_cast<Reg>(r)] = it->second;
                forbidden.insert(it->second);
            } else if (r < proto.numparams) {
                std::string p = "a" + std::to_string(r + 1);
                if (!forbidden.count(p)) {
                    reg_names_cache[static_cast<Reg>(r)] = p;
                    forbidden.insert(p);
                }
            }
        }
        uint32_t next_idx = max_r + 1;
        for (uint32_t r = 0; r <= max_r; ++r) {
            if (reg_names_cache.count(static_cast<Reg>(r))) continue;
            std::string cand = "variable" + std::to_string(r);
            if (!forbidden.count(cand)) {
                reg_names_cache[static_cast<Reg>(r)] = cand;
                forbidden.insert(cand);
            } else {
                while (forbidden.count("variable" + std::to_string(next_idx))) ++next_idx;
                cand = "variable" + std::to_string(next_idx++);
                reg_names_cache[static_cast<Reg>(r)] = cand;
                forbidden.insert(cand);
            }
        }
        used_names = std::move(forbidden);
    }

    std::string reg_name(Reg r) const {
        auto cit = reg_names_cache.find(r);
        if (cit != reg_names_cache.end()) return cit->second;
        auto it = debug_names.find(r);
        if (it != debug_names.end() && is_lua_ident(it->second)) return it->second;
        if (r < proto.numparams) return "a" + std::to_string(r + 1);
        return "variable" + std::to_string(r);
    }

    ExprPtr reg_expr(Reg r) const {
        return Expr::name(reg_name(r));
    }

    ExprPtr rk_expr(const Rk& rk) const {
        switch (rk.kind) {
            case RkKind::R: return reg_expr(static_cast<Reg>(rk.u));
            case RkKind::K: return constant_to_expr(proto, rk.u);
            case RkKind::Int: return Expr::integer(rk.i);
            case RkKind::Flt: return Expr::floating(rk.f);
            case RkKind::Nil: return Expr::nil();
            case RkKind::Bool: return Expr::boolean(rk.b);
        }
        return Expr::nil();
    }

    std::string upval_name(uint16_t u) const {
        if (u < upvalue_names.size() && !upvalue_names[u].empty()) return upvalue_names[u];
        if (u < proto.upvalue_names.size() && !proto.upvalue_names[u].empty()) return proto.upvalue_names[u];
        return "upv" + std::to_string(u);
    }
};

// Forward declare recursive function decompiler
std::shared_ptr<FuncBody> decompile_proto(
    const Proto& proto,
    const std::vector<std::string>& upnames);

// ---------------------------------------------------------------------------
// Expression / Statement lifting for one basic block
// ---------------------------------------------------------------------------

struct LiftedBlock {
    Block stmts;
    ExprPtr cond; // For Branch terminators (true when jumping to succs[0])
    std::optional<Reg> for_base;
    std::optional<uint16_t> tfor_nvars;
    std::optional<std::array<Reg, 3>> for_init;
    bool is_for_prep = false;
    bool is_for_loop = false;
    bool is_tfor_call = false;
    bool is_tfor_loop = false;
};

// Track pending method call from NAMECALL -> CALL
struct PendingNamecall {
    Reg base = 0;
    ExprPtr obj;
    std::string method;
};

void lift_block(
    const Proto& proto,
    const Decoded& d,
    const DecompContext& ctx,
    const FlowNode& node,
    LiftedBlock& out) {

    std::optional<PendingNamecall> pending_nc;
    std::optional<Reg> last_multret_reg;
    bool last_multret_is_vararg = false;
    std::unordered_map<Reg, std::vector<ExprPtr>> multret_calls;

    auto emit_assign = [&](Reg dst, ExprPtr rhs) {
        out.stmts.push_back(Stat::assign({ctx.reg_expr(dst)}, {std::move(rhs)}));
    };

    for (size_t pc : node.pcs) {
        const Ins& ins = d.ins[pc];
        std::visit([&](const auto& op) {
            using T = std::decay_t<decltype(op)>;
            if constexpr (std::is_same_v<T, InsMove>) {
                emit_assign(op.a, ctx.reg_expr(op.b));
            } else if constexpr (std::is_same_v<T, InsLoadK>) {
                emit_assign(op.a, constant_to_expr(proto, op.k));
            } else if constexpr (std::is_same_v<T, InsLoadImm>) {
                emit_assign(op.a, ctx.rk_expr(op.v));
            } else if constexpr (std::is_same_v<T, InsLoadBool>) {
                emit_assign(op.a, Expr::boolean(op.val));
            } else if constexpr (std::is_same_v<T, InsLoadNil>) {
                for (Reg r = op.a; r <= op.last; ++r) {
                    emit_assign(r, Expr::nil());
                }
            } else if constexpr (std::is_same_v<T, InsGetUpval>) {
                emit_assign(op.a, Expr::name(ctx.upval_name(op.up)));
            } else if constexpr (std::is_same_v<T, InsSetUpval>) {
                out.stmts.push_back(Stat::assign({Expr::name(ctx.upval_name(op.up))}, {ctx.rk_expr(op.val)}));
            } else if constexpr (std::is_same_v<T, InsGetGlobal>) {
                auto ke = constant_to_expr(proto, op.k);
                if (const auto* s = std::get_if<ExprStr>(&ke->data); s && is_lua_ident(s->bytes)) {
                    emit_assign(op.a, Expr::name(s->bytes));
                } else {
                    emit_assign(op.a, Expr::index(Expr::name("_G"), ke));
                }
            } else if constexpr (std::is_same_v<T, InsSetGlobal>) {
                auto ke = constant_to_expr(proto, op.k);
                if (const auto* s = std::get_if<ExprStr>(&ke->data); s && is_lua_ident(s->bytes)) {
                    out.stmts.push_back(Stat::assign({Expr::name(s->bytes)}, {ctx.reg_expr(op.a)}));
                } else {
                    out.stmts.push_back(Stat::assign({Expr::index(Expr::name("_G"), ke)}, {ctx.reg_expr(op.a)}));
                }
            } else if constexpr (std::is_same_v<T, InsGetImport>) {
                emit_assign(op.a, import_to_expr(proto, op.path));
            } else if constexpr (std::is_same_v<T, InsGetTable>) {
                emit_assign(op.a, Expr::index(ctx.reg_expr(op.t), ctx.rk_expr(op.key)));
            } else if constexpr (std::is_same_v<T, InsSetTable>) {
                out.stmts.push_back(Stat::assign({Expr::index(ctx.reg_expr(op.t), ctx.rk_expr(op.key))}, {ctx.rk_expr(op.val)}));
            } else if constexpr (std::is_same_v<T, InsNewTable>) {
                emit_assign(op.a, Expr::table());
            } else if constexpr (std::is_same_v<T, InsDupTable>) {
                std::vector<TableField> fields;
                if (op.k < proto.constants.size()) {
                    if (const auto* tc = std::get_if<TableConstant>(&proto.constants[op.k].value)) {
                        for (size_t idx = 0; idx < tc->keys.size(); ++idx) {
                            auto ke = constant_to_expr(proto, tc->keys[idx]);
                            ExprPtr ve = Expr::nil();
                            if (idx < tc->values.size() && tc->values[idx] >= 0) {
                                ve = constant_to_expr(proto, static_cast<uint32_t>(tc->values[idx]));
                            }
                            if (const auto* ks = std::get_if<ExprStr>(&ke->data); ks && is_lua_ident(ks->bytes)) {
                                fields.push_back(TableField::name_field(ks->bytes, std::move(ve)));
                            } else {
                                fields.push_back(TableField::index_field(ke, std::move(ve)));
                            }
                        }
                    }
                }
                emit_assign(op.a, Expr::table(std::move(fields)));
            } else if constexpr (std::is_same_v<T, InsSelfOp>) {
                ExprPtr key_expr = ctx.rk_expr(op.key);
                if (const auto* ks = std::get_if<ExprStr>(&key_expr->data); ks && is_lua_ident(ks->bytes)) {
                    pending_nc = PendingNamecall{op.a, ctx.reg_expr(op.obj), ks->bytes};
                } else {
                    emit_assign(op.a + 1, ctx.reg_expr(op.obj));
                    emit_assign(op.a, Expr::index(ctx.reg_expr(op.obj), key_expr));
                }
            } else if constexpr (std::is_same_v<T, InsArith>) {
                emit_assign(op.a, Expr::binop(op.op, ctx.rk_expr(op.l), ctx.rk_expr(op.r)));
            } else if constexpr (std::is_same_v<T, InsUnary>) {
                emit_assign(op.a, Expr::unop(op.op, ctx.reg_expr(op.b)));
            } else if constexpr (std::is_same_v<T, InsConcat>) {
                ExprPtr acc = ctx.reg_expr(op.b);
                for (Reg r = op.b + 1; r <= op.c; ++r) {
                    acc = Expr::binop(BinOp::Concat, acc, ctx.reg_expr(r));
                }
                emit_assign(op.a, std::move(acc));
            } else if constexpr (std::is_same_v<T, InsSetList>) {
                if (op.n) {
                    for (uint16_t i = 0; i < *op.n; ++i) {
                        out.stmts.push_back(Stat::assign(
                            {Expr::index(ctx.reg_expr(op.a), Expr::integer(static_cast<int64_t>(op.first) + i))},
                            {ctx.reg_expr(op.src + i)}));
                    }
                }
            } else if constexpr (std::is_same_v<T, InsCall>) {
                ExprPtr call_expr;
                if (pending_nc && pending_nc->base == op.a) {
                    std::vector<ExprPtr> args;
                    if (op.nargs) {
                        // First arg is self (R(a+1)), skip it
                        for (uint16_t i = 1; i < *op.nargs; ++i) {
                            args.push_back(ctx.reg_expr(op.args + i));
                        }
                    } else if (last_multret_reg && *last_multret_reg >= op.args) {
                        for (Reg r = op.args + 1; r < *last_multret_reg; ++r) {
                            args.push_back(ctx.reg_expr(r));
                        }
                        if (last_multret_is_vararg) args.push_back(Expr::vararg());
                        else args.push_back(ctx.reg_expr(*last_multret_reg));
                    } else if (last_multret_is_vararg) {
                        args.push_back(Expr::vararg());
                    }
                    call_expr = Expr::method(pending_nc->obj, pending_nc->method, std::move(args));
                    pending_nc.reset();
                } else {
                    std::vector<ExprPtr> args;
                    if (op.nargs) {
                        for (uint16_t i = 0; i < *op.nargs; ++i) {
                            args.push_back(ctx.reg_expr(op.args + i));
                        }
                    } else if (last_multret_reg && *last_multret_reg >= op.args) {
                        for (Reg r = op.args; r < *last_multret_reg; ++r) {
                            args.push_back(ctx.reg_expr(r));
                        }
                        if (last_multret_is_vararg) args.push_back(Expr::vararg());
                        else args.push_back(ctx.reg_expr(*last_multret_reg));
                    } else if (last_multret_is_vararg) {
                        args.push_back(Expr::vararg());
                    }
                    call_expr = Expr::call(ctx.reg_expr(op.a), std::move(args));
                }

                last_multret_reg.reset();
                last_multret_is_vararg = false;
                if (!op.nret) {
                    emit_assign(op.a, std::move(call_expr));
                    last_multret_reg = op.a;
                    last_multret_is_vararg = false;
                } else if (*op.nret == 0) {
                    out.stmts.push_back(Stat::call(std::move(call_expr)));
                } else if (*op.nret == 1) {
                    emit_assign(op.a, std::move(call_expr));
                } else {
                    std::vector<ExprPtr> lhs;
                    for (uint16_t i = 0; i < *op.nret; ++i) {
                        lhs.push_back(ctx.reg_expr(op.a + i));
                    }
                    out.stmts.push_back(Stat::assign(std::move(lhs), {std::move(call_expr)}));
                }
            } else if constexpr (std::is_same_v<T, InsVarArg>) {
                if (!op.n) {
                    emit_assign(op.a, Expr::vararg());
                    last_multret_reg = op.a;
                    last_multret_is_vararg = true;
                } else if (*op.n == 1) {
                    emit_assign(op.a, Expr::vararg());
                    last_multret_reg.reset();
                    last_multret_is_vararg = false;
                } else if (*op.n > 1) {
                    std::vector<ExprPtr> lhs;
                    for (uint16_t i = 0; i < *op.n; ++i) lhs.push_back(ctx.reg_expr(op.a + i));
                    out.stmts.push_back(Stat::assign(std::move(lhs), {Expr::vararg()}));
                }
            } else if constexpr (std::is_same_v<T, InsClosure>) {
                if (op.idx < proto.p.size()) {
                    std::vector<std::string> child_ups;
                    for (const auto& c : op.caps) {
                        if (c.kind == Cap::Kind::Up) child_ups.push_back(ctx.upval_name(c.idx));
                        else child_ups.push_back(ctx.reg_name(c.idx));
                    }
                    auto body = decompile_proto(proto.p[op.idx], child_ups);
                    emit_assign(op.a, Expr::func(std::move(body)));
                } else {
                    emit_assign(op.a, Expr::func(std::make_shared<FuncBody>()));
                }
            } else if constexpr (std::is_same_v<T, InsClose>) {
                // Close upvalues is implicit in Luau source scoping.
            } else {
                // Data / Unknown / terminator ops handled below.
            }
        }, ins);
    }

    // Lift terminator
    if (node.term_pc) {
        const Ins& tins = d.ins[*node.term_pc];
        if (const auto* br = std::get_if<InsBranch>(&tins)) {
            ExprPtr c;
            if (br->cond.is_truthy) {
                c = ctx.reg_expr(br->cond.truthy_reg);
            } else {
                BinOp bop = BinOp::Eq;
                if (br->cond.op == CmpOp::Lt) bop = BinOp::Lt;
                else if (br->cond.op == CmpOp::Le) bop = BinOp::Le;
                c = Expr::binop(bop, ctx.rk_expr(br->cond.lhs), ctx.rk_expr(br->cond.rhs));
            }
            out.cond = br->negate ? negate_expr(std::move(c)) : std::move(c);
        } else if (const auto* lbj = std::get_if<InsLoadBoolJump>(&tins)) {
            emit_assign(lbj->a, Expr::boolean(lbj->val));
        } else if (const auto* ret = std::get_if<InsReturn>(&tins)) {
            std::vector<ExprPtr> vals;
            if (ret->n) {
                for (uint16_t i = 0; i < *ret->n; ++i) {
                    vals.push_back(ctx.reg_expr(ret->a + i));
                }
            } else if (last_multret_reg && *last_multret_reg >= ret->a) {
                for (Reg r = ret->a; r < *last_multret_reg; ++r) {
                    vals.push_back(ctx.reg_expr(r));
                }
                if (last_multret_is_vararg) {
                    vals.push_back(Expr::vararg());
                } else {
                    vals.push_back(ctx.reg_expr(*last_multret_reg));
                }
            } else {
                // No preceding vararg multret; return the register directly rather than fabricating `...`.
                vals.push_back(ctx.reg_expr(ret->a));
            }
            out.stmts.push_back(Stat::ret(std::move(vals)));
        } else if (const auto* fp = std::get_if<InsForPrep>(&tins)) {
            out.is_for_prep = true;
            out.for_base = fp->a;
            out.for_init = {fp->init[0], fp->init[1], fp->init[2]};
        } else if (const auto* fl = std::get_if<InsForLoop>(&tins)) {
            out.is_for_loop = true;
            out.for_base = fl->a;
        } else if (const auto* tfc = std::get_if<InsTForCall>(&tins)) {
            out.is_tfor_call = true;
            out.for_base = tfc->a;
            out.tfor_nvars = tfc->nvars;
        } else if (const auto* tfl = std::get_if<InsTForLoop>(&tins)) {
            out.is_tfor_loop = true;
            out.for_base = tfl->a >= 2 ? static_cast<Reg>(tfl->a - 2) : 0;
        }
    }
}

// ---------------------------------------------------------------------------
// Local expression folding (single-block temp propagation, NOT deobfuscator)
// ---------------------------------------------------------------------------

void replace_name_in_expr(ExprPtr& e, const std::string& target, const ExprPtr& repl, int& count) {
    if (!e) return;
    if (const auto* n = std::get_if<ExprName>(&e->data)) {
        if (n->name == target) {
            e = repl;
            count++;
        }
        return;
    }
    std::visit([&](auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprIndex>) {
            replace_name_in_expr(node.table, target, repl, count);
            replace_name_in_expr(node.key, target, repl, count);
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            replace_name_in_expr(node.lhs, target, repl, count);
            replace_name_in_expr(node.rhs, target, repl, count);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            replace_name_in_expr(node.operand, target, repl, count);
        } else if constexpr (std::is_same_v<T, ExprParen>) {
            replace_name_in_expr(node.inner, target, repl, count);
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            replace_name_in_expr(node.func, target, repl, count);
            for (auto& a : node.args) replace_name_in_expr(a, target, repl, count);
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            replace_name_in_expr(node.obj, target, repl, count);
            for (auto& a : node.args) replace_name_in_expr(a, target, repl, count);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (auto& f : node.fields) {
                replace_name_in_expr(f.key, target, repl, count);
                replace_name_in_expr(f.value, target, repl, count);
            }
        }
    }, e->data);
}

int count_name_in_expr(const ExprPtr& e, const std::string& target) {
    if (!e) return 0;
    if (const auto* n = std::get_if<ExprName>(&e->data)) {
        return n->name == target ? 1 : 0;
    }
    int c = 0;
    std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprIndex>) {
            c += count_name_in_expr(node.table, target) + count_name_in_expr(node.key, target);
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            c += count_name_in_expr(node.lhs, target) + count_name_in_expr(node.rhs, target);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            c += count_name_in_expr(node.operand, target);
        } else if constexpr (std::is_same_v<T, ExprParen>) {
            c += count_name_in_expr(node.inner, target);
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            c += count_name_in_expr(node.func, target);
            for (const auto& a : node.args) c += count_name_in_expr(a, target);
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            c += count_name_in_expr(node.obj, target);
            for (const auto& a : node.args) c += count_name_in_expr(a, target);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (const auto& f : node.fields) {
                c += count_name_in_expr(f.key, target) + count_name_in_expr(f.value, target);
            }
        }
    }, e->data);
    return c;
}

bool is_simple_foldable(const Expr& e) {
    return e.is_literal() ||
           std::holds_alternative<ExprName>(e.data) ||
           std::holds_alternative<ExprIndex>(e.data) ||
           std::holds_alternative<ExprBinOp>(e.data) ||
           std::holds_alternative<ExprUnOp>(e.data);
}

void fold_block_temps(LiftedBlock& lb) {
    // Only fold a defining statement `vN = expr` into the immediately following
    // statement (or branch cond) when `vN` is used exactly once and isn't a closure/table mutation.
    auto& s = lb.stmts;
    for (size_t i = 0; i < s.size();) {
        auto* asgn = std::get_if<StatAssign>(&s[i].data);
        if (!asgn || asgn->lhs.size() != 1 || asgn->rhs.size() != 1) { ++i; continue; }
        auto* lname = std::get_if<ExprName>(&asgn->lhs[0]->data);
        auto is_temp_var = [](const std::string& nm) {
            size_t start = 0;
            if (nm.size() >= 9 && nm.compare(0, 8, "variable") == 0) start = 8;
            else if (nm.size() >= 2 && nm[0] == 'v') start = 1;
            else return false;
            for (size_t k = start; k < nm.size(); ++k) {
                if (!std::isdigit(static_cast<unsigned char>(nm[k]))) return false;
            }
            return true;
        };
        if (!lname || !is_temp_var(lname->name)) { ++i; continue; }
        if (!is_simple_foldable(*asgn->rhs[0])) { ++i; continue; }

        bool folded = false;
        if (i + 1 < s.size()) {
            auto& next = s[i + 1];
            int uses = 0;
            bool safe = false;
            std::visit([&](const auto& n) {
                using T = std::decay_t<decltype(n)>;
                if constexpr (std::is_same_v<T, StatAssign>) {
                    safe = true;
                    for (const auto& r : n.rhs) uses += count_name_in_expr(r, lname->name);
                    for (const auto& l : n.lhs) {
                        if (const auto* idx = std::get_if<ExprIndex>(&l->data)) {
                            uses += count_name_in_expr(idx->table, lname->name);
                            uses += count_name_in_expr(idx->key, lname->name);
                        }
                    }
                } else if constexpr (std::is_same_v<T, StatCall>) {
                    safe = true;
                    uses = count_name_in_expr(n.expr, lname->name);
                } else if constexpr (std::is_same_v<T, StatReturn>) {
                    safe = true;
                    for (const auto& v : n.values) uses += count_name_in_expr(v, lname->name);
                }
            }, next.data);

            // Don't fold across a redefinition in the same statement
            bool redefined_after = false;
            for (size_t k = i + 2; k < s.size(); ++k) {
                if (const auto* na = std::get_if<StatAssign>(&s[k].data)) {
                    for (const auto& r : na->rhs) {
                        if (count_name_in_expr(r, lname->name) > 0) { redefined_after = true; break; }
                    }
                    for (const auto& l : na->lhs) {
                        if (const auto* ln = std::get_if<ExprName>(&l->data); ln && ln->name == lname->name) {
                            goto done_check;
                        }
                    }
                } else if (const auto* ret = std::get_if<StatReturn>(&s[k].data)) {
                    for (const auto& v : ret->values) {
                        if (count_name_in_expr(v, lname->name) > 0) { redefined_after = true; break; }
                    }
                } else if (const auto* c = std::get_if<StatCall>(&s[k].data)) {
                    if (count_name_in_expr(c->expr, lname->name) > 0) { redefined_after = true; break; }
                }
                if (redefined_after) break;
            }
            done_check:
            if (lb.cond && count_name_in_expr(lb.cond, lname->name) > 0) redefined_after = true;

            if (safe && uses == 1 && !redefined_after) {
                int repl_count = 0;
                std::visit([&](auto& n) {
                    using T = std::decay_t<decltype(n)>;
                    if constexpr (std::is_same_v<T, StatAssign>) {
                        for (auto& r : n.rhs) replace_name_in_expr(r, lname->name, asgn->rhs[0], repl_count);
                        for (auto& l : n.lhs) {
                            if (auto* idx = std::get_if<ExprIndex>(&l->data)) {
                                replace_name_in_expr(idx->table, lname->name, asgn->rhs[0], repl_count);
                                replace_name_in_expr(idx->key, lname->name, asgn->rhs[0], repl_count);
                            }
                        }
                    } else if constexpr (std::is_same_v<T, StatCall>) {
                        replace_name_in_expr(n.expr, lname->name, asgn->rhs[0], repl_count);
                    } else if constexpr (std::is_same_v<T, StatReturn>) {
                        for (auto& v : n.values) replace_name_in_expr(v, lname->name, asgn->rhs[0], repl_count);
                    }
                }, next.data);
                if (repl_count == 1) {
                    s.erase(s.begin() + static_cast<ptrdiff_t>(i));
                    folded = true;
                }
            }
        } else if (lb.cond && count_name_in_expr(lb.cond, lname->name) == 1) {
            int repl_count = 0;
            replace_name_in_expr(lb.cond, lname->name, asgn->rhs[0], repl_count);
            if (repl_count == 1) {
                s.erase(s.begin() + static_cast<ptrdiff_t>(i));
                folded = true;
            }
        }
        if (folded) { if (i > 0) --i; } else { ++i; }
    }
}

// ---------------------------------------------------------------------------
// AST Passes (prune labels, luau_continue, luau_dispatch, local placement)
// ---------------------------------------------------------------------------

void for_each_child_block(Stat& s, const std::function<void(Block&)>& fn) {
    std::visit([&](auto& n) {
        using T = std::decay_t<decltype(n)>;
        if constexpr (std::is_same_v<T, StatDo>) { fn(n.body); }
        else if constexpr (std::is_same_v<T, StatWhile>) { fn(n.body); }
        else if constexpr (std::is_same_v<T, StatRepeat>) { fn(n.body); }
        else if constexpr (std::is_same_v<T, StatNumFor>) { fn(n.body); }
        else if constexpr (std::is_same_v<T, StatGenFor>) { fn(n.body); }
        else if constexpr (std::is_same_v<T, StatIf>) {
            for (auto& br : n.branches) fn(br.second);
            if (n.else_body) fn(*n.else_body);
        }
    }, s.data);
}

void collect_gotos(const Block& b, std::set<std::string>& out) {
    for (const auto& s : b) {
        if (const auto* g = std::get_if<StatGoto>(&s.data)) {
            out.insert(g->label);
        } else {
            Stat copy = s;
            for_each_child_block(copy, [&](Block& c) { collect_gotos(c, out); });
        }
    }
}

void prune_labels(Block& b) {
    std::set<std::string> targets;
    collect_gotos(b, targets);
    auto strip = [&](auto&& self, Block& blk) -> void {
        Block out;
        out.reserve(blk.size());
        for (auto& s : blk) {
            if (const auto* l = std::get_if<StatLabel>(&s.data)) {
                if (targets.count(l->label) == 0) continue;
            }
            for_each_child_block(s, [&](Block& c) { self(self, c); });
            out.push_back(std::move(s));
        }
        blk = std::move(out);
    };
    strip(strip, b);
}

// Port of astpass::luau_continue: jumps to trailing labels of innermost enclosing loop become `continue`.
void luau_continue(Block& b) {
    auto trailing = [](const Block& body) -> std::set<std::string> {
        std::set<std::string> res;
        for (auto it = body.rbegin(); it != body.rend(); ++it) {
            if (const auto* l = std::get_if<StatLabel>(&it->data)) res.insert(l->label);
            else break;
        }
        return res;
    };
    auto walk = [&](auto&& self, Block& blk, const std::set<std::string>& ends) -> void {
        for (auto& s : blk) {
            if (auto* g = std::get_if<StatGoto>(&s.data)) {
                if (ends.count(g->label)) g->label = CONTINUE_LABEL;
            } else if (std::holds_alternative<StatWhile>(s.data) ||
                       std::holds_alternative<StatRepeat>(s.data) ||
                       std::holds_alternative<StatNumFor>(s.data) ||
                       std::holds_alternative<StatGenFor>(s.data)) {
                for_each_child_block(s, [&](Block& c) { self(self, c, trailing(c)); });
            } else {
                for_each_child_block(s, [&](Block& c) { self(self, c, ends); });
            }
        }
    };
    walk(walk, b, {});
    prune_labels(b);
}

bool has_goto_or_label(const Block& b) {
    for (const auto& s : b) {
        if (const auto* g = std::get_if<StatGoto>(&s.data)) {
            if (g->label != CONTINUE_LABEL) return true;
        } else if (std::holds_alternative<StatLabel>(s.data)) {
            return true;
        } else {
            Stat copy = s;
            bool found = false;
            for_each_child_block(copy, [&](Block& c) { found |= has_goto_or_label(c); });
            if (found) return true;
        }
    }
    return false;
}

// Port of astpass::luau_dispatch: convert flat goto/label code into a `__pc` state-machine loop.
void collect_assigned_vars(const Block& b, const std::set<std::string>& params, std::vector<std::string>& order, std::set<std::string>& seen) {
    auto record = [&](const std::string& n) {
        if (params.count(n) == 0 && seen.count(n) == 0 && is_lua_ident(n) && n != "_G") {
            seen.insert(n);
            order.push_back(n);
        }
    };
    for (const auto& s : b) {
        if (const auto* a = std::get_if<StatAssign>(&s.data)) {
            for (const auto& l : a->lhs) {
                if (const auto* n = std::get_if<ExprName>(&l->data)) {
                    record(n->name);
                }
            }
        } else {
            Stat copy = s;
            for_each_child_block(copy, [&](Block& c) { collect_assigned_vars(c, params, order, seen); });
        }
    }
}

// ---------------------------------------------------------------------------
// Structuring: emits structured control flow when reducible, else flat + __pc
// ---------------------------------------------------------------------------

std::string blk_label(size_t b) {
    return "L" + std::to_string(b);
}

Block emit_flat(const FlowGraph& flow, const std::vector<LiftedBlock>& blocks, const DecompContext& ctx) {
    Block out;
    std::vector<size_t> order;
    for (size_t b = 0; b < flow.nodes.size(); ++b) {
        if (flow.nodes[b].reachable) order.push_back(b);
    }

    for (size_t idx = 0; idx < order.size(); ++idx) {
        size_t b = order[idx];
        size_t next_b = (idx + 1 < order.size()) ? order[idx + 1] : INVALID_BLK;
        const auto& node = flow.nodes[b];
        const auto& lb = blocks[b];

        out.push_back(Stat::label(blk_label(b)));
        for (const auto& s : lb.stmts) out.push_back(s);

        if (node.term == TermKind::Goto && !node.succs.empty()) {
            if (node.succs[0] != next_b) {
                out.push_back(Stat::goto_label(blk_label(node.succs[0])));
            }
        } else if (node.term == TermKind::Branch && node.succs.size() == 2) {
            size_t t_blk = node.succs[0];
            size_t f_blk = node.succs[1];
            if (f_blk == next_b) {
                out.push_back(Stat::if_stmt({{lb.cond ? lb.cond : Expr::boolean(true), {Stat::goto_label(blk_label(t_blk))}}}));
            } else if (t_blk == next_b) {
                out.push_back(Stat::if_stmt({{negate_expr(lb.cond), {Stat::goto_label(blk_label(f_blk))}}}));
            } else {
                out.push_back(Stat::if_stmt(
                    {{lb.cond ? lb.cond : Expr::boolean(true), {Stat::goto_label(blk_label(t_blk))}}},
                    Block{Stat::goto_label(blk_label(f_blk))}));
            }
        } else if (node.term == TermKind::ForPrep && !node.succs.empty()) {
            if (node.succs[0] != next_b) {
                out.push_back(Stat::goto_label(blk_label(node.succs[0])));
            }
        } else if (node.term == TermKind::ForLoop && node.succs.size() == 2 && lb.for_base) {
            Reg a = *lb.for_base;
            ExprPtr var = ctx.reg_expr(a + 2);
            ExprPtr limit = ctx.reg_expr(a);
            ExprPtr step = ctx.reg_expr(a + 1);
            out.push_back(Stat::assign({var}, {Expr::binop(BinOp::Add, var, step)}));
            ExprPtr cond = Expr::binop(BinOp::Or,
                Expr::binop(BinOp::And, Expr::binop(BinOp::Gt, step, Expr::integer(0)), Expr::binop(BinOp::Le, var, limit)),
                Expr::binop(BinOp::And, Expr::binop(BinOp::Le, step, Expr::integer(0)), Expr::binop(BinOp::Ge, var, limit)));
            out.push_back(Stat::if_stmt({{cond, {Stat::goto_label(blk_label(node.succs[0]))}}}));
            if (node.succs[1] != next_b) {
                out.push_back(Stat::goto_label(blk_label(node.succs[1])));
            }
        } else if (node.term == TermKind::TForCall && !node.succs.empty()) {
            if (lb.for_base && lb.tfor_nvars) {
                Reg a = *lb.for_base;
                std::vector<ExprPtr> lhs;
                for (uint16_t k = 0; k < *lb.tfor_nvars; ++k) {
                    lhs.push_back(ctx.reg_expr(static_cast<Reg>(a + 3 + k)));
                }
                ExprPtr call_e = Expr::call(ctx.reg_expr(a), {ctx.reg_expr(a + 1), ctx.reg_expr(a + 2)});
                out.push_back(Stat::assign(std::move(lhs), {std::move(call_e)}));
            }
            if (node.succs[0] != next_b) {
                out.push_back(Stat::goto_label(blk_label(node.succs[0])));
            }
        } else if (node.term == TermKind::TForLoop && node.succs.size() == 2 && lb.for_base) {
            Reg a = *lb.for_base;
            ExprPtr v0 = ctx.reg_expr(a + 3);
            ExprPtr ctl = ctx.reg_expr(a + 2);
            out.push_back(Stat::if_stmt({{Expr::binop(BinOp::Ne, v0, Expr::nil()), {
                Stat::assign({ctl}, {v0}),
                Stat::goto_label(blk_label(node.succs[0]))
            }}}));
            if (node.succs[1] != next_b) {
                out.push_back(Stat::goto_label(blk_label(node.succs[1])));
            }
        }
    }

    (void)ctx;
    return out;
}

// Advanced structured recursive emitter for Luau control flow:
//   - if / elseif / else diamonds
//   - guard clauses (early return / break / continue)
//   - numeric for loops (FORNPREP / FORNLOOP)
//   - generic for loops (FORGPREP* / TForCall / TForLoop)
//   - natural while loops (back-edge to branch header)
//   - repeat..until loops (branch latch jumping back to header)
// Falls back to emit_flat + luau_dispatch only for genuinely irreducible graphs.
bool try_emit_structured(
    const FlowGraph& flow,
    const std::vector<LiftedBlock>& blocks,
    const DecompContext& ctx,
    Block& out) {

    const size_t N = flow.nodes.size();

    // Detect natural loops: back-edge (latch -> hdr) where hdr dominates latch.
    std::unordered_map<size_t, std::vector<size_t>> loop_latches;
    for (size_t u = 0; u < N; ++u) {
        if (!flow.nodes[u].reachable) continue;
        for (size_t v : flow.nodes[u].succs) {
            if (v < N && flow.nodes[v].reachable && flow.dominates(v, u)) {
                loop_latches[v].push_back(u);
            }
        }
    }

    auto compute_loop_body = [&](size_t hdr) -> std::unordered_set<size_t> {
        std::unordered_set<size_t> body;
        auto it = loop_latches.find(hdr);
        if (it == loop_latches.end()) return body;
        body.insert(hdr);
        std::vector<size_t> work;
        for (size_t l : it->second) {
            if (body.insert(l).second) work.push_back(l);
        }
        while (!work.empty()) {
            size_t x = work.back();
            work.pop_back();
            for (size_t p : flow.nodes[x].preds) {
                if (p < N && flow.nodes[p].reachable && body.insert(p).second) {
                    work.push_back(p);
                }
            }
        }
        return body;
    };

    // BFS shortest-distance map from a start block, respecting stop and excluding header re-entry.
    auto bfs_dist = [&](size_t start, size_t stop, const std::unordered_set<size_t>& active_hdrs) {
        std::unordered_map<size_t, size_t> dist;
        if (start == INVALID_BLK || start >= N || !flow.nodes[start].reachable) return dist;
        std::vector<size_t> q;
        dist[start] = 0;
        q.push_back(start);
        size_t qi = 0;
        while (qi < q.size() && qi < 256) {
            size_t u = q[qi++];
            if (u == stop) continue;
            if (active_hdrs.count(u) && u != start) continue;
            size_t du = dist[u];
            for (size_t v : flow.nodes[u].succs) {
                if (v < N && flow.nodes[v].reachable && !dist.count(v)) {
                    dist[v] = du + 1;
                    q.push_back(v);
                }
            }
        }
        return dist;
    };

    // Find nearest common merge point reachable from both a and b (bounded by stop).
    auto find_merge = [&](size_t a, size_t b, size_t stop, const std::unordered_set<size_t>& active_hdrs) -> size_t {
        auto da = bfs_dist(a, stop, active_hdrs);
        auto db = bfs_dist(b, stop, active_hdrs);
        size_t best = INVALID_BLK;
        size_t best_score = static_cast<size_t>(-1);
        for (const auto& [node, d1] : da) {
            auto it = db.find(node);
            if (it == db.end()) continue;
            if (node == stop) continue;
            size_t score = d1 + it->second;
            if (score < best_score) {
                best_score = score;
                best = node;
            }
        }
        return best;
    };

    auto make_if = [](ExprPtr cond, Block then_b, Block else_b = {}) -> Stat {
        if (!cond) cond = Expr::boolean(true);
        // Flatten `else { if ... end }` into `elseif`.
        std::vector<std::pair<ExprPtr, Block>> branches;
        branches.emplace_back(std::move(cond), std::move(then_b));
        while (else_b.size() == 1) {
            auto* nested = std::get_if<StatIf>(&else_b[0].data);
            if (!nested) break;
            for (auto& nb : nested->branches) {
                branches.push_back(std::move(nb));
            }
            Block next_else = nested->else_body ? std::move(*nested->else_body) : Block{};
            else_b = std::move(next_else);
        }
        std::optional<Block> opt_else;
        if (!else_b.empty()) opt_else = std::move(else_b);
        return Stat::if_stmt(std::move(branches), std::move(opt_else));
    };

    auto ends_with_return_or_exit = [&](size_t blk) -> bool {
        return blk < N && (flow.nodes[blk].term == TermKind::Return || flow.nodes[blk].term == TermKind::Exit);
    };

    std::unordered_set<size_t> visited;
    std::unordered_set<size_t> active_hdrs;

    int step_budget = 8000;
    auto emit_range = [&](auto&& self, size_t b, size_t stop, size_t loop_cont, size_t loop_brk, Block& dst, int depth) -> bool {
        if (depth > 64 || --step_budget <= 0) return false;
        while (b != INVALID_BLK && b != stop) {
            if (b == loop_brk && loop_brk != INVALID_BLK) {
                dst.push_back(Stat::brk());
                return true;
            }
            if (b == loop_cont && loop_cont != INVALID_BLK) {
                dst.push_back(Stat::cont());
                return true;
            }
            if (b >= N || !flow.nodes[b].reachable) return true;
            if (visited.count(b)) return false;

            const auto& node = flow.nodes[b];
            const auto& lb = blocks[b];

            // --- Case 1: Natural while loop header (branch with back-edge) ---
            if (node.term == TermKind::Branch && node.succs.size() == 2 &&
                loop_latches.count(b) && !active_hdrs.count(b)) {
                auto lbody_set = compute_loop_body(b);
                size_t t_blk = node.succs[0];
                size_t f_blk = node.succs[1];
                bool t_in = lbody_set.count(t_blk) > 0;
                bool f_in = lbody_set.count(f_blk) > 0;
                // Only emit while-loop if one branch enters the loop body and the other exits it.
                if (t_in != f_in) {
                    visited.insert(b);
                    active_hdrs.insert(b);
                    size_t enter_blk = t_in ? t_blk : f_blk;
                    size_t exit_blk  = t_in ? f_blk : t_blk;
                    ExprPtr wcond = t_in ? (lb.cond ? lb.cond : Expr::boolean(true))
                                         : negate_expr(lb.cond);

                    // Emit header setup statements before/inside condition safely
                    Block body_blk;
                    auto save_v = visited;
                    bool ok = self(self, enter_blk, b, b, exit_blk, body_blk, depth + 1);
                    active_hdrs.erase(b);
                    if (ok && lb.stmts.empty()) {
                        dst.push_back(Stat::while_loop(std::move(wcond), std::move(body_blk)));
                        b = exit_blk;
                        continue;
                    }
                    if (ok && !lb.stmts.empty()) {
                        // Emit `while true do <hdr stmts> if not <wcond> then break end <body> end`
                        Block wrap;
                        for (const auto& s : lb.stmts) wrap.push_back(s);
                        wrap.push_back(make_if(negate_expr(std::move(wcond)), {Stat::brk()}));
                        for (auto& s : body_blk) wrap.push_back(std::move(s));
                        dst.push_back(Stat::while_loop(Expr::boolean(true), std::move(wrap)));
                        b = exit_blk;
                        continue;
                    }
                    visited = save_v;
                }
            }

            // --- Case 1b: Natural repeat..until loop (single Branch latch jumping back to b) ---
            if (loop_latches.count(b) && loop_latches[b].size() == 1 && !active_hdrs.count(b)) {
                size_t latch = loop_latches[b][0];
                if (latch != b && latch < N && flow.nodes[latch].term == TermKind::Branch &&
                    flow.nodes[latch].succs.size() == 2) {
                    size_t lt = flow.nodes[latch].succs[0];
                    size_t lf = flow.nodes[latch].succs[1];
                    bool loop_on_t = (lt == b);
                    bool loop_on_f = (lf == b);
                    if (loop_on_t != loop_on_f) {
                        size_t exit_blk = loop_on_t ? lf : lt;
                        auto save_v = visited;
                        active_hdrs.insert(b);
                        Block rbody;
                        // Emit body up to latch, then append latch statements.
                        bool ok = self(self, b, latch, latch, exit_blk, rbody, depth + 1);
                        if (ok && !visited.count(latch)) {
                            visited.insert(latch);
                            for (const auto& s : blocks[latch].stmts) rbody.push_back(s);
                            ExprPtr lcond = blocks[latch].cond ? blocks[latch].cond : Expr::boolean(true);
                            // Repeat loops while loop_cond is true, so `until` condition is its negation.
                            ExprPtr until_cond = loop_on_t ? negate_expr(std::move(lcond)) : std::move(lcond);
                            active_hdrs.erase(b);
                            dst.push_back(Stat::repeat_loop(std::move(rbody), std::move(until_cond)));
                            b = exit_blk;
                            continue;
                        }
                        active_hdrs.erase(b);
                        visited = save_v;
                    }
                }
            }

            visited.insert(b);
            for (const auto& s : lb.stmts) dst.push_back(s);

            if (node.term == TermKind::Return || node.term == TermKind::Exit) {
                return true;
            }
            if (node.term == TermKind::Goto) {
                if (node.succs.empty()) return true;
                b = node.succs[0];
                continue;
            }

            // --- Case 2: Numeric for loop (FORNPREP -> FORNLOOP) ---
            if (node.term == TermKind::ForPrep && node.succs.size() == 1 && lb.for_init && lb.for_base) {
                size_t loop_hdr = node.succs[0];
                if (loop_hdr < N && flow.nodes[loop_hdr].term == TermKind::ForLoop &&
                    flow.nodes[loop_hdr].succs.size() == 2) {
                    size_t body_start = flow.nodes[loop_hdr].succs[0];
                    size_t after_loop = flow.nodes[loop_hdr].succs[1];
                    visited.insert(loop_hdr);

                    std::string var_name = ctx.reg_name((*lb.for_init)[0]);
                    ExprPtr from_e = ctx.reg_expr((*lb.for_init)[0]);
                    ExprPtr to_e = ctx.reg_expr((*lb.for_init)[1]);
                    ExprPtr step_e = ctx.reg_expr((*lb.for_init)[2]);

                    for (int k = 0; k < 3 && !dst.empty(); ++k) {
                        const auto* a = std::get_if<StatAssign>(&dst.back().data);
                        if (!a || a->lhs.size() != 1 || a->rhs.size() != 1) break;
                        const auto* ln = std::get_if<ExprName>(&a->lhs[0]->data);
                        if (!ln) break;
                        if (ln->name == ctx.reg_name((*lb.for_init)[0])) { from_e = a->rhs[0]; dst.pop_back(); }
                        else if (ln->name == ctx.reg_name((*lb.for_init)[1])) { to_e = a->rhs[0]; dst.pop_back(); }
                        else if (ln->name == ctx.reg_name((*lb.for_init)[2])) { step_e = a->rhs[0]; dst.pop_back(); }
                        else break;
                    }
                    if (const auto* si = std::get_if<ExprInt>(&step_e->data); si && si->val == 1) {
                        step_e.reset();
                    }

                    Block body_blk;
                    auto save_v = visited;
                    if (self(self, body_start, loop_hdr, loop_hdr, after_loop, body_blk, depth + 1)) {
                        dst.push_back(Stat::num_for(var_name, from_e, to_e, step_e, std::move(body_blk)));
                        b = after_loop;
                        continue;
                    }
                    visited = save_v;
                }
                return false;
            }

            // --- Case 3: Generic for loop (TForCall -> TForLoop) ---
            if (node.term == TermKind::TForCall && node.succs.size() == 1 && lb.for_base && lb.tfor_nvars) {
                size_t loop_blk = node.succs[0];
                if (loop_blk < N && flow.nodes[loop_blk].term == TermKind::TForLoop &&
                    flow.nodes[loop_blk].succs.size() == 2) {
                    size_t body_start = flow.nodes[loop_blk].succs[0];
                    size_t after_loop = flow.nodes[loop_blk].succs[1];
                    visited.insert(loop_blk);

                    Reg base = *lb.for_base;
                    uint16_t nvars = *lb.tfor_nvars;
                    std::vector<std::string> vars;
                    for (uint16_t i = 0; i < nvars; ++i) {
                        vars.push_back(ctx.reg_name(static_cast<Reg>(base + 3 + i)));
                    }

                    // Default iterator expressions are the 3 generator registers (gen, state, ctrl).
                    std::vector<ExprPtr> iters = {
                        ctx.reg_expr(base),
                        ctx.reg_expr(static_cast<Reg>(base + 1)),
                        ctx.reg_expr(static_cast<Reg>(base + 2))
                    };
                    // If the preceding statement assigned all 3 generator registers (e.g. `v2, v3, v4 = ipairs(v0)`), fold it.
                    if (!dst.empty()) {
                        const auto* a = std::get_if<StatAssign>(&dst.back().data);
                        if (a && a->lhs.size() == 3 && !a->rhs.empty()) {
                            const auto* l0 = std::get_if<ExprName>(&a->lhs[0]->data);
                            const auto* l1 = std::get_if<ExprName>(&a->lhs[1]->data);
                            const auto* l2 = std::get_if<ExprName>(&a->lhs[2]->data);
                            if (l0 && l1 && l2 &&
                                l0->name == ctx.reg_name(base) &&
                                l1->name == ctx.reg_name(static_cast<Reg>(base + 1)) &&
                                l2->name == ctx.reg_name(static_cast<Reg>(base + 2))) {
                                iters = a->rhs;
                                dst.pop_back();
                            }
                        }
                    }

                    Block body_blk;
                    auto save_v = visited;
                    if (self(self, body_start, b, b, after_loop, body_blk, depth + 1)) {
                        dst.push_back(Stat::gen_for(std::move(vars), std::move(iters), std::move(body_blk)));
                        b = after_loop;
                        continue;
                    }
                    visited = save_v;
                }
                return false;
            }

            // --- Case 4: Branch (if / elseif / else / guard clause) ---
            if (node.term == TermKind::Branch && node.succs.size() == 2) {
                size_t t_blk = node.succs[0];
                size_t f_blk = node.succs[1];
                ExprPtr cond = lb.cond ? lb.cond : Expr::boolean(true);

                // 4a. Early return / break / continue guard on t_blk: `if cond then <t_blk> end; <f_blk>`
                if (t_blk == loop_brk && loop_brk != INVALID_BLK && f_blk != stop) {
                    dst.push_back(make_if(cond, {Stat::brk()}));
                    b = f_blk;
                    continue;
                }
                if (f_blk == loop_brk && loop_brk != INVALID_BLK && t_blk != stop) {
                    dst.push_back(make_if(negate_expr(cond), {Stat::brk()}));
                    b = t_blk;
                    continue;
                }
                if (t_blk == loop_cont && loop_cont != INVALID_BLK && f_blk != stop) {
                    dst.push_back(make_if(cond, {Stat::cont()}));
                    b = f_blk;
                    continue;
                }
                if (f_blk == loop_cont && loop_cont != INVALID_BLK && t_blk != stop) {
                    dst.push_back(make_if(negate_expr(cond), {Stat::cont()}));
                    b = t_blk;
                    continue;
                }

                // 4b. Simple one-sided if: `if not cond then <f_blk..t_blk> end; <t_blk>`
                if (t_blk == stop && f_blk != stop) {
                    Block body_b;
                    auto save_v = visited;
                    if (self(self, f_blk, t_blk, loop_cont, loop_brk, body_b, depth + 1)) {
                        dst.push_back(make_if(negate_expr(cond), std::move(body_b)));
                        return true;
                    }
                    visited = save_v;
                }
                if (f_blk == stop && t_blk != stop) {
                    Block body_b;
                    auto save_v = visited;
                    if (self(self, t_blk, f_blk, loop_cont, loop_brk, body_b, depth + 1)) {
                        dst.push_back(make_if(cond, std::move(body_b)));
                        return true;
                    }
                    visited = save_v;
                }

                // 4c. Guard clause where one branch terminates early (`return`/`exit`),
                // including shared short return blocks (e.g. multiple guards jumping to `return`).
                auto is_inlinable_return = [&](size_t target) {
                    if (!ends_with_return_or_exit(target)) return false;
                    if (flow.nodes[target].preds.size() == 1 && !visited.count(target)) return true;
                    return blocks[target].stmts.size() <= 4;
                };
                if (is_inlinable_return(t_blk)) {
                    Block early_b = blocks[t_blk].stmts;
                    if (flow.nodes[t_blk].preds.size() == 1) visited.insert(t_blk);
                    dst.push_back(make_if(cond, std::move(early_b)));
                    b = f_blk;
                    continue;
                }
                if (is_inlinable_return(f_blk)) {
                    Block early_b = blocks[f_blk].stmts;
                    if (flow.nodes[f_blk].preds.size() == 1) visited.insert(f_blk);
                    dst.push_back(make_if(negate_expr(cond), std::move(early_b)));
                    b = t_blk;
                    continue;
                }

                // 4d. Two-branch diamond: `if cond then <t..merge> else <f..merge> end; <merge>`
                size_t merge = find_merge(t_blk, f_blk, stop, active_hdrs);
                if (merge != INVALID_BLK && merge != t_blk && merge != f_blk) {
                    auto save_v = visited;
                    Block then_b, else_b;
                    bool ok_t = self(self, t_blk, merge, loop_cont, loop_brk, then_b, depth + 1);
                    bool ok_f = ok_t && self(self, f_blk, merge, loop_cont, loop_brk, else_b, depth + 1);
                    if (ok_t && ok_f) {
                        dst.push_back(make_if(cond, std::move(then_b), std::move(else_b)));
                        b = merge;
                        continue;
                    }
                    visited = save_v;
                }

                // 4e. Simple one-sided if where one branch actually flows into the other
                if (merge == t_blk && f_blk != t_blk && !visited.count(f_blk)) {
                    auto save_v = visited;
                    Block body_b;
                    if (self(self, f_blk, t_blk, loop_cont, loop_brk, body_b, depth + 1)) {
                        dst.push_back(make_if(negate_expr(cond), std::move(body_b)));
                        b = t_blk;
                        continue;
                    }
                    visited = save_v;
                }
                if (merge == f_blk && t_blk != f_blk && !visited.count(t_blk)) {
                    auto save_v = visited;
                    Block body_b;
                    if (self(self, t_blk, f_blk, loop_cont, loop_brk, body_b, depth + 1)) {
                        dst.push_back(make_if(cond, std::move(body_b)));
                        b = f_blk;
                        continue;
                    }
                    visited = save_v;
                }

                // 4f. Fork-to-stop (both branches end with return/break/continue/stop)
                {
                    auto save_v = visited;
                    Block then_b, else_b;
                    bool ok_t = self(self, t_blk, stop, loop_cont, loop_brk, then_b, depth + 1);
                    bool ok_f = ok_t && self(self, f_blk, stop, loop_cont, loop_brk, else_b, depth + 1);
                    if (ok_t && ok_f) {
                        dst.push_back(make_if(cond, std::move(then_b), std::move(else_b)));
                        return true;
                    }
                    visited = save_v;
                }

                return false;
            }

            return false;
        }
        return true;
    };

    return emit_range(emit_range, flow.entry, INVALID_BLK, INVALID_BLK, INVALID_BLK, out, 0);
}


// Check if an expression is provably truthy in Luau (safe for `cond and A or B` ternary folding).
bool is_provably_truthy(const ExprPtr& e) {
    if (!e) return false;
    return std::holds_alternative<ExprInt>(e->data) ||
           std::holds_alternative<ExprFloat>(e->data) ||
           std::holds_alternative<ExprStr>(e->data) ||
           std::holds_alternative<ExprTable>(e->data) ||
           std::holds_alternative<ExprFunc>(e->data) ||
           std::holds_alternative<ExprTrue>(e->data);
}

bool same_name_expr(const ExprPtr& a, const ExprPtr& b) {
    if (!a || !b) return false;
    auto* na = std::get_if<ExprName>(&a->data);
    auto* nb = std::get_if<ExprName>(&b->data);
    return na && nb && na->name == nb->name;
}

bool is_simple_single_assign(const Block& blk, std::string& out_name, ExprPtr& out_rhs) {
    if (blk.size() != 1) return false;
    auto* as = std::get_if<StatAssign>(&blk[0].data);
    if (!as || as->lhs.size() != 1 || as->rhs.size() != 1) return false;
    auto* nm = std::get_if<ExprName>(&as->lhs[0]->data);
    if (!nm) return false;
    out_name = nm->name;
    out_rhs = as->rhs[0];
    return true;
}

bool is_negated_of(const ExprPtr& maybe_not, const ExprPtr& inner) {
    if (!maybe_not || !inner) return false;
    if (auto* u = std::get_if<ExprUnOp>(&maybe_not->data); u && u->op == UnOp::Not) {
        return same_name_expr(u->operand, inner);
    }
    return false;
}

// Recover idiomatic Luau `and`/`or` and ternary `cond and A or B` expressions from structured if blocks.
void recover_luau_exprs(Block& blk) {
    for (auto& s : blk) {
        for_each_child_block(s, recover_luau_exprs);
    }
    for (size_t i = 0; i < blk.size(); ++i) {
        auto* iff = std::get_if<StatIf>(&blk[i].data);
        if (!iff || iff->branches.size() != 1) continue;
        ExprPtr cond = iff->branches[0].first;
        const Block& t_b = iff->branches[0].second;

        // Pattern A: `if cond then x = A else x = B end`
        if (iff->else_body) {
            std::string n1, n2;
            ExprPtr e1, e2;
            if (is_simple_single_assign(t_b, n1, e1) &&
                is_simple_single_assign(*iff->else_body, n2, e2) && n1 == n2) {
                if (same_name_expr(cond, e1) && !same_name_expr(cond, e2)) {
                    // `if cond then x = cond else x = B end` => `x = cond or B`
                    blk[i] = Stat::assign({Expr::name(n1)}, {Expr::binop(BinOp::Or, cond, e2)});
                    continue;
                }
                if (same_name_expr(cond, e2) && !same_name_expr(cond, e1)) {
                    // `if cond then x = A else x = cond end` => `x = cond and A`
                    blk[i] = Stat::assign({Expr::name(n1)}, {Expr::binop(BinOp::And, cond, e1)});
                    continue;
                }
                if (is_provably_truthy(e1)) {
                    // `if cond then x = truthy else x = B end` => `x = cond and truthy or B`
                    ExprPtr and_e = Expr::binop(BinOp::And, cond, e1);
                    blk[i] = Stat::assign({Expr::name(n1)}, {Expr::binop(BinOp::Or, and_e, e2)});
                    continue;
                }
            }
        }

        // Pattern B: `x = cond; if not x then x = B end` => `x = cond or B`
        //            `x = cond; if x then x = B end`     => `x = cond and B`
        if (!iff->else_body && i > 0) {
            auto* prev = std::get_if<StatAssign>(&blk[i - 1].data);
            std::string n_if;
            ExprPtr e_if;
            if (prev && prev->lhs.size() == 1 && prev->rhs.size() == 1 &&
                is_simple_single_assign(t_b, n_if, e_if)) {
                auto* pn = std::get_if<ExprName>(&prev->lhs[0]->data);
                if (pn && pn->name == n_if) {
                    if (is_negated_of(cond, prev->lhs[0])) {
                        prev->rhs[0] = Expr::binop(BinOp::Or, prev->rhs[0], e_if);
                        blk.erase(blk.begin() + static_cast<std::ptrdiff_t>(i));
                        --i;
                        continue;
                    }
                    if (same_name_expr(cond, prev->lhs[0])) {
                        prev->rhs[0] = Expr::binop(BinOp::And, prev->rhs[0], e_if);
                        blk.erase(blk.begin() + static_cast<std::ptrdiff_t>(i));
                        --i;
                        continue;
                    }
                }
            }
        }
    }
}


// ---------------------------------------------------------------------------
// Post-structuring AST readability passes
// ---------------------------------------------------------------------------

bool expr_is_bool_or_cmp(const ExprPtr& e) {
    if (!e) return false;
    if (std::holds_alternative<ExprTrue>(e->data) || std::holds_alternative<ExprFalse>(e->data)) return true;
    if (const auto* b = std::get_if<ExprBinOp>(&e->data)) {
        return b->op == BinOp::Eq || b->op == BinOp::Ne ||
               b->op == BinOp::Lt || b->op == BinOp::Le ||
               b->op == BinOp::Gt || b->op == BinOp::Ge;
    }
    return false;
}

void simplify_negations_expr(ExprPtr& e) {
    if (!e) return;
    std::visit([](auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprBinOp>) {
            simplify_negations_expr(node.lhs);
            simplify_negations_expr(node.rhs);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            simplify_negations_expr(node.operand);
        } else if constexpr (std::is_same_v<T, ExprIndex>) {
            simplify_negations_expr(node.table);
            simplify_negations_expr(node.key);
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            simplify_negations_expr(node.func);
            for (auto& a : node.args) simplify_negations_expr(a);
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            simplify_negations_expr(node.obj);
            for (auto& a : node.args) simplify_negations_expr(a);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (auto& f : node.fields) {
                simplify_negations_expr(f.key);
                simplify_negations_expr(f.value);
            }
        }
    }, e->data);

    auto* u = std::get_if<ExprUnOp>(&e->data);
    if (!u || u->op != UnOp::Not || !u->operand) return;

    if (std::holds_alternative<ExprTrue>(u->operand->data)) {
        e = Expr::boolean(false);
        return;
    }
    if (std::holds_alternative<ExprFalse>(u->operand->data)) {
        e = Expr::boolean(true);
        return;
    }
    if (auto* inner_u = std::get_if<ExprUnOp>(&u->operand->data);
        inner_u && inner_u->op == UnOp::Not && expr_is_bool_or_cmp(inner_u->operand)) {
        e = inner_u->operand;
        return;
    }
    if (auto* b = std::get_if<ExprBinOp>(&u->operand->data)) {
        std::optional<BinOp> inv;
        switch (b->op) {
            case BinOp::Eq: inv = BinOp::Ne; break;
            case BinOp::Ne: inv = BinOp::Eq; break;
            case BinOp::Lt: inv = BinOp::Ge; break;
            case BinOp::Ge: inv = BinOp::Lt; break;
            case BinOp::Le: inv = BinOp::Gt; break;
            case BinOp::Gt: inv = BinOp::Le; break;
            default: break;
        }
        if (inv) {
            e = Expr::binop(*inv, b->lhs, b->rhs);
            return;
        }
    }
}

void for_each_expr_in_stat(Stat& s, const std::function<void(ExprPtr&)>& fn) {
    std::visit([&](auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, StatAssign>) {
            for (auto& e : node.lhs) fn(e);
            for (auto& e : node.rhs) fn(e);
        } else if constexpr (std::is_same_v<T, StatLocal>) {
            for (auto& e : node.values) fn(e);
        } else if constexpr (std::is_same_v<T, StatCall>) {
            fn(node.expr);
        } else if constexpr (std::is_same_v<T, StatReturn>) {
            for (auto& e : node.values) fn(e);
        } else if constexpr (std::is_same_v<T, StatIf>) {
            for (auto& [c, _] : node.branches) fn(c);
        } else if constexpr (std::is_same_v<T, StatWhile>) {
            fn(node.cond);
        } else if constexpr (std::is_same_v<T, StatRepeat>) {
            fn(node.cond);
        } else if constexpr (std::is_same_v<T, StatNumFor>) {
            fn(node.from);
            fn(node.to);
            if (node.step) fn(node.step);
        } else if constexpr (std::is_same_v<T, StatGenFor>) {
            for (auto& e : node.iters) fn(e);
        }
    }, s.data);
}

void simplify_negations(Block& blk) {
    for (auto& s : blk) {
        for_each_expr_in_stat(s, simplify_negations_expr);
        for_each_child_block(s, simplify_negations);
    }
}

bool is_safe_call_base(const ExprPtr& e) {
    if (!e) return false;
    return std::holds_alternative<ExprName>(e->data) ||
           std::holds_alternative<ExprIndex>(e->data) ||
           std::holds_alternative<ExprCall>(e->data) ||
           std::holds_alternative<ExprMethod>(e->data);
}

// Fold self-reassigning chains like:
//   v0 = game; v0 = v0:GetService("Players")  => v0 = game:GetService("Players")
//   v8 = require; v8 = v8(v7.Config)          => v8 = require(v7.Config)
//   v15 = script; v15 = v15.Parent            => v15 = script.Parent
void fold_call_temps(Block& blk) {
    for (auto& s : blk) {
        for_each_child_block(s, fold_call_temps);
    }

    // Remove trivial `v = v` self-assignments
    blk.erase(std::remove_if(blk.begin(), blk.end(), [](const Stat& s) {
        const auto* a = std::get_if<StatAssign>(&s.data);
        if (!a || a->lhs.size() != 1 || a->rhs.size() != 1) return false;
        return same_name_expr(a->lhs[0], a->rhs[0]);
    }), blk.end());

    auto is_used_after = [&](size_t start_idx, const std::string& vname) -> bool {
        for (size_t k = start_idx; k < blk.size(); ++k) {
            bool found_read = false;
            bool found_redef = false;
            std::visit([&](const auto& n) {
                using T = std::decay_t<decltype(n)>;
                if constexpr (std::is_same_v<T, StatAssign>) {
                    for (const auto& r : n.rhs) {
                        if (count_name_in_expr(r, vname) > 0) found_read = true;
                    }
                    for (const auto& l : n.lhs) {
                        if (const auto* ix = std::get_if<ExprIndex>(&l->data)) {
                            if (count_name_in_expr(ix->table, vname) > 0 ||
                                count_name_in_expr(ix->key, vname) > 0) found_read = true;
                        }
                    }
                    if (!found_read) {
                        for (const auto& l : n.lhs) {
                            if (const auto* ln = std::get_if<ExprName>(&l->data); ln && ln->name == vname) {
                                found_redef = true;
                            }
                        }
                    }
                } else if constexpr (std::is_same_v<T, StatCall>) {
                    if (count_name_in_expr(n.expr, vname) > 0) found_read = true;
                } else if constexpr (std::is_same_v<T, StatReturn>) {
                    for (const auto& v : n.values) {
                        if (count_name_in_expr(v, vname) > 0) found_read = true;
                    }
                } else {
                    // Conservative for control-flow statements / closures / loops.
                    found_read = true;
                }
            }, blk[k].data);
            if (found_read) return true;
            if (found_redef) return false;
        }
        return false;
    };

    auto try_fold_into_expr = [&](ExprPtr& target, const ExprPtr& lhs_expr, const ExprPtr& rhs_expr, const std::string& vname) -> bool {
        if (!target) return false;
        if (auto* m = std::get_if<ExprMethod>(&target->data)) {
            if (same_name_expr(m->obj, lhs_expr)) {
                for (const auto& arg : m->args) {
                    if (count_name_in_expr(arg, vname) > 0) return false;
                }
                m->obj = rhs_expr;
                return true;
            }
        } else if (auto* c = std::get_if<ExprCall>(&target->data)) {
            if (same_name_expr(c->func, lhs_expr)) {
                for (const auto& arg : c->args) {
                    if (count_name_in_expr(arg, vname) > 0) return false;
                }
                c->func = rhs_expr;
                return true;
            }
        } else if (auto* ix = std::get_if<ExprIndex>(&target->data)) {
            if (same_name_expr(ix->table, lhs_expr) && count_name_in_expr(ix->key, vname) == 0) {
                ix->table = rhs_expr;
                return true;
            }
        }
        return false;
    };

    size_t i = 0;
    while (i + 1 < blk.size()) {
        auto* prev = std::get_if<StatAssign>(&blk[i].data);
        if (!prev || prev->lhs.size() != 1 || prev->rhs.size() != 1) { ++i; continue; }
        auto* pn = std::get_if<ExprName>(&prev->lhs[0]->data);
        if (!pn || !is_safe_call_base(prev->rhs[0])) { ++i; continue; }
        const std::string& vname = pn->name;

        bool folded = false;
        if (auto* next = std::get_if<StatAssign>(&blk[i + 1].data)) {
            if (next->lhs.size() == 1 && next->rhs.size() == 1) {
                auto* nn = std::get_if<ExprName>(&next->lhs[0]->data);
                bool same_var = (nn && nn->name == vname);
                bool can_fold_cross = (!same_var && !is_used_after(i + 2, vname));
                if (same_var || can_fold_cross) {
                    folded = try_fold_into_expr(next->rhs[0], prev->lhs[0], prev->rhs[0], vname);
                }
            }
        } else if (auto* call = std::get_if<StatCall>(&blk[i + 1].data)) {
            if (!is_used_after(i + 2, vname)) {
                folded = try_fold_into_expr(call->expr, prev->lhs[0], prev->rhs[0], vname);
            }
        }

        if (folded) {
            blk.erase(blk.begin() + static_cast<std::ptrdiff_t>(i));
            if (i > 0) --i;
            continue;
        }
        ++i;
    }
}

bool is_const_key_expr(const ExprPtr& e) {
    if (!e) return false;
    return std::holds_alternative<ExprInt>(e->data) ||
           std::holds_alternative<ExprFloat>(e->data) ||
           std::holds_alternative<ExprStr>(e->data) ||
           std::holds_alternative<ExprTrue>(e->data) ||
           std::holds_alternative<ExprFalse>(e->data);
}

// Reconstruct table literals from sequential initialization:
//   t = {}; t.a = 1; t.b = 2  =>  t = { a = 1, b = 2 }
//   t = {}; t[1] = x; t[2] = y => t = { x, y }
void reconstruct_table_literals(Block& blk) {
    for (auto& s : blk) {
        for_each_child_block(s, reconstruct_table_literals);
    }

    for (size_t i = 0; i < blk.size(); ++i) {
        auto* as = std::get_if<StatAssign>(&blk[i].data);
        if (!as || as->lhs.size() != 1 || as->rhs.size() != 1) continue;
        auto* tn = std::get_if<ExprName>(&as->lhs[0]->data);
        if (!tn) continue;
        auto* tbl = std::get_if<ExprTable>(&as->rhs[0]->data);
        if (!tbl) continue;

        const std::string& tname = tn->name;
        int64_t next_arr_idx = 1;
        for (const auto& f : tbl->fields) {
            if (f.kind == TableField::Kind::Value) ++next_arr_idx;
        }

        while (i + 1 < blk.size() && tbl->fields.size() < 64) {
            auto* nxt = std::get_if<StatAssign>(&blk[i + 1].data);
            if (!nxt || nxt->lhs.size() != 1 || nxt->rhs.size() != 1) break;
            auto* ix = std::get_if<ExprIndex>(&nxt->lhs[0]->data);
            if (!ix || !same_name_expr(ix->table, as->lhs[0])) break;
            if (!is_const_key_expr(ix->key)) break;
            if (count_name_in_expr(nxt->rhs[0], tname) > 0) break;

            if (const auto* ki = std::get_if<ExprInt>(&ix->key->data); ki && ki->val == next_arr_idx) {
                tbl->fields.push_back(TableField::value_field(nxt->rhs[0]));
                ++next_arr_idx;
            } else if (const auto* ks = std::get_if<ExprStr>(&ix->key->data); ks && is_lua_ident(ks->bytes)) {
                // If DUPTABLE already pre-allocated this key with nil, update in place!
                bool updated = false;
                for (auto& ef : tbl->fields) {
                    if (ef.kind == TableField::Kind::Name && ef.name == ks->bytes &&
                        ef.value && std::holds_alternative<ExprNil>(ef.value->data)) {
                        ef.value = nxt->rhs[0];
                        updated = true;
                        break;
                    }
                }
                if (!updated) {
                    tbl->fields.push_back(TableField::name_field(ks->bytes, nxt->rhs[0]));
                }
            } else {
                tbl->fields.push_back(TableField::index_field(ix->key, nxt->rhs[0]));
            }
            blk.erase(blk.begin() + static_cast<std::ptrdiff_t>(i + 1));
        }
    }
}

void collect_used_names_expr(const ExprPtr& e, std::set<std::string>& out) {
    if (!e) return;
    std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprName>) {
            out.insert(node.name);
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            collect_used_names_expr(node.lhs, out);
            collect_used_names_expr(node.rhs, out);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            collect_used_names_expr(node.operand, out);
        } else if constexpr (std::is_same_v<T, ExprIndex>) {
            collect_used_names_expr(node.table, out);
            collect_used_names_expr(node.key, out);
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            collect_used_names_expr(node.func, out);
            for (const auto& a : node.args) collect_used_names_expr(a, out);
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            collect_used_names_expr(node.obj, out);
            for (const auto& a : node.args) collect_used_names_expr(a, out);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (const auto& f : node.fields) {
                collect_used_names_expr(f.key, out);
                collect_used_names_expr(f.value, out);
            }
        }
    }, e->data);
}

void collect_used_names_stat(Stat& s, std::set<std::string>& out) {
    for_each_expr_in_stat(s, [&](ExprPtr& e) { collect_used_names_expr(e, out); });
    for_each_child_block(s, [&](Block& sub) {
        for (auto& ss : sub) collect_used_names_stat(ss, out);
    });
}

// Declare locals cleanly at first top-level single assignment when safe,
// grouping only variables first assigned inside nested blocks at function top.
void emit_scoped_locals(Block& body, const std::set<std::string>& skip) {
    std::set<std::string> hoisted;
    std::vector<std::string> hoist_order;
    std::set<std::string> declared = skip;
    std::set<std::string> seen_used;

    for (size_t i = 0; i < body.size(); ++i) {
        auto* as = std::get_if<StatAssign>(&body[i].data);
        if (as && as->lhs.size() == 1 && as->rhs.size() == 1) {
            if (auto* nm = std::get_if<ExprName>(&as->lhs[0]->data)) {
                // Collect names read by RHS first
                std::set<std::string> rhs_used;
                collect_used_names_expr(as->rhs[0], rhs_used);
                for (const auto& u : rhs_used) seen_used.insert(u);

                if (!declared.count(nm->name) && !seen_used.count(nm->name) && !rhs_used.count(nm->name)) {
                    declared.insert(nm->name);
                    body[i] = Stat::local({nm->name}, {as->rhs[0]});
                    continue;
                }
            }
        }

        // Track names assigned inside nested/multi-target statements that still need hoisting.
        std::vector<std::string> sub_assigned;
        std::set<std::string> sub_seen;
        Block single{body[i]};
        collect_assigned_vars(single, declared, sub_assigned, sub_seen);
        for (const auto& v : sub_assigned) {
            if (hoisted.insert(v).second) {
                hoist_order.push_back(v);
                declared.insert(v);
            }
        }
        collect_used_names_stat(body[i], seen_used);
    }

    if (!hoist_order.empty()) {
        // Chunk into lines of at most 16 names if needed for readability
        body.insert(body.begin(), Stat::local(std::move(hoist_order)));
    }
}

std::shared_ptr<FuncBody> decompile_proto(
    const Proto& proto,
    const std::vector<std::string>& upnames);

// ---------------------------------------------------------------------------
// Expression / Statement lifting for one basic block
// ---------------------------------------------------------------------------


bool expr_is_pure(const ExprPtr& e) {
    if (!e) return true;
    return std::visit([](const auto& node) -> bool {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprCall> || std::is_same_v<T, ExprMethod>) {
            return false;
        } else if constexpr (std::is_same_v<T, ExprIndex>) {
            return expr_is_pure(node.table) && expr_is_pure(node.key);
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            return expr_is_pure(node.lhs) && expr_is_pure(node.rhs);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            return expr_is_pure(node.operand);
        } else if constexpr (std::is_same_v<T, ExprParen>) {
            return expr_is_pure(node.inner);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (const auto& fld : node.fields) {
                if (fld.key && !expr_is_pure(fld.key)) return false;
                if (!expr_is_pure(fld.value)) return false;
            }
            return true;
        } else {
            return true;
        }
    }, e->data);
}

void strip_dead_after_terminator(Block& blk) {
    for (size_t i = 0; i < blk.size(); ++i) {
        if (std::holds_alternative<StatReturn>(blk[i].data) ||
            std::holds_alternative<StatBreak>(blk[i].data) ||
            std::holds_alternative<StatContinue>(blk[i].data)) {
            blk.resize(i + 1);
            return;
        }
        for_each_child_block(blk[i], strip_dead_after_terminator);
    }
}

void strip_trailing_bare_returns(Block& blk) {
    while (!blk.empty()) {
        if (const auto* rt = std::get_if<StatReturn>(&blk.back().data); rt && rt->values.empty()) {
            blk.pop_back();
            continue;
        }
        if (auto* iff = std::get_if<StatIf>(&blk.back().data)) {
            for (auto& br : iff->branches) {
                strip_trailing_bare_returns(br.second);
            }
            if (iff->else_body) {
                strip_trailing_bare_returns(*iff->else_body);
                if (iff->else_body->empty()) {
                    iff->else_body.reset();
                }
            }
            if (iff->branches.size() == 1 && iff->branches[0].second.empty() && !iff->else_body &&
                expr_is_pure(iff->branches[0].first)) {
                blk.pop_back();
                continue;
            }
        }
        break;
    }
}

void collapse_nested_ifs(Block& blk) {
    for (auto& st : blk) {
        for_each_child_block(st, collapse_nested_ifs);
        while (auto* outer = std::get_if<StatIf>(&st.data)) {
            if (outer->branches.size() != 1 || outer->else_body) break;
            auto& inner_blk = outer->branches[0].second;
            if (inner_blk.size() != 1) break;
            auto* inner = std::get_if<StatIf>(&inner_blk[0].data);
            if (!inner || inner->branches.size() != 1 || inner->else_body) break;
            ExprPtr combined = Expr::binop(BinOp::And, outer->branches[0].first, inner->branches[0].first);
            Block moved = std::move(inner->branches[0].second);
            outer->branches[0].first = std::move(combined);
            outer->branches[0].second = std::move(moved);
        }
    }
}


void collect_expr_reads(const ExprPtr& e, std::set<std::string>& out) {
    if (!e) return;
    std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprName>) {
            out.insert(node.name);
        } else if constexpr (std::is_same_v<T, ExprIndex>) {
            collect_expr_reads(node.table, out);
            collect_expr_reads(node.key, out);
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            collect_expr_reads(node.lhs, out);
            collect_expr_reads(node.rhs, out);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            collect_expr_reads(node.operand, out);
        } else if constexpr (std::is_same_v<T, ExprParen>) {
            collect_expr_reads(node.inner, out);
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            collect_expr_reads(node.func, out);
            for (const auto& a : node.args) collect_expr_reads(a, out);
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            collect_expr_reads(node.obj, out);
            for (const auto& a : node.args) collect_expr_reads(a, out);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (const auto& fld : node.fields) {
                if (fld.key) collect_expr_reads(fld.key, out);
                collect_expr_reads(fld.value, out);
            }
        } else if constexpr (std::is_same_v<T, ExprFunc>) {
            if (node.body) {
                // Any name referenced inside a nested closure is conservatively treated as read.
                std::function<void(const Block&)> walk_fn = [&](const Block& b) {
                    for (const auto& st : b) {
                        std::visit([&](const auto& sd) {
                            using S = std::decay_t<decltype(sd)>;
                            if constexpr (std::is_same_v<S, StatAssign>) {
                                for (const auto& t : sd.lhs) collect_expr_reads(t, out);
                                for (const auto& v : sd.rhs) collect_expr_reads(v, out);
                            } else if constexpr (std::is_same_v<S, StatLocal>) {
                                for (const auto& n : sd.names) out.insert(n);
                                for (const auto& v : sd.values) collect_expr_reads(v, out);
                            } else if constexpr (std::is_same_v<S, StatReturn>) {
                                for (const auto& v : sd.values) collect_expr_reads(v, out);
                            } else if constexpr (std::is_same_v<S, StatCall>) {
                                collect_expr_reads(sd.expr, out);
                            } else if constexpr (std::is_same_v<S, StatIf>) {
                                for (const auto& br : sd.branches) {
                                    collect_expr_reads(br.first, out);
                                    walk_fn(br.second);
                                }
                                if (sd.else_body) walk_fn(*sd.else_body);
                            } else if constexpr (std::is_same_v<S, StatWhile>) {
                                collect_expr_reads(sd.cond, out);
                                walk_fn(sd.body);
                            } else if constexpr (std::is_same_v<S, StatRepeat>) {
                                collect_expr_reads(sd.cond, out);
                                walk_fn(sd.body);
                            } else if constexpr (std::is_same_v<S, StatNumFor>) {
                                out.insert(sd.var);
                                collect_expr_reads(sd.from, out);
                                collect_expr_reads(sd.to, out);
                                if (sd.step) collect_expr_reads(sd.step, out);
                                walk_fn(sd.body);
                            } else if constexpr (std::is_same_v<S, StatGenFor>) {
                                for (const auto& v : sd.vars) out.insert(v);
                                for (const auto& it : sd.iters) collect_expr_reads(it, out);
                                walk_fn(sd.body);
                            }
                        }, st.data);
                    }
                };
                walk_fn(node.body->body);
            }
        }
    }, e->data);
}

void collect_block_reads(const Block& blk, std::set<std::string>& out) {
    for (const auto& st : blk) {
        std::visit([&](const auto& sd) {
            using S = std::decay_t<decltype(sd)>;
            if constexpr (std::is_same_v<S, StatAssign>) {
                for (const auto& t : sd.lhs) {
                    if (const auto* idx = std::get_if<ExprIndex>(&t->data)) {
                        collect_expr_reads(idx->table, out);
                        collect_expr_reads(idx->key, out);
                    }
                }
                for (const auto& v : sd.rhs) collect_expr_reads(v, out);
            } else if constexpr (std::is_same_v<S, StatLocal>) {
                for (const auto& v : sd.values) collect_expr_reads(v, out);
            } else if constexpr (std::is_same_v<S, StatReturn>) {
                for (const auto& v : sd.values) collect_expr_reads(v, out);
            } else if constexpr (std::is_same_v<S, StatCall>) {
                collect_expr_reads(sd.expr, out);
            } else if constexpr (std::is_same_v<S, StatIf>) {
                for (const auto& br : sd.branches) {
                    collect_expr_reads(br.first, out);
                    collect_block_reads(br.second, out);
                }
                if (sd.else_body) collect_block_reads(*sd.else_body, out);
            } else if constexpr (std::is_same_v<S, StatWhile>) {
                collect_expr_reads(sd.cond, out);
                collect_block_reads(sd.body, out);
            } else if constexpr (std::is_same_v<S, StatRepeat>) {
                collect_expr_reads(sd.cond, out);
                collect_block_reads(sd.body, out);
            } else if constexpr (std::is_same_v<S, StatNumFor>) {
                collect_expr_reads(sd.from, out);
                collect_expr_reads(sd.to, out);
                if (sd.step) collect_expr_reads(sd.step, out);
                collect_block_reads(sd.body, out);
            } else if constexpr (std::is_same_v<S, StatGenFor>) {
                for (const auto& it : sd.iters) collect_expr_reads(it, out);
                collect_block_reads(sd.body, out);
            }
        }, st.data);
    }
}

void collect_nested_closure_vars(const Block& blk, std::set<std::string>& pinned) {
    auto visit_expr = [&](auto&& self_e, const ExprPtr& e) -> void {
        if (!e) return;
        std::visit([&](const auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, ExprFunc>) {
                collect_expr_reads(e, pinned);
            } else if constexpr (std::is_same_v<T, ExprIndex>) {
                self_e(self_e, node.table);
                self_e(self_e, node.key);
            } else if constexpr (std::is_same_v<T, ExprBinOp>) {
                self_e(self_e, node.lhs);
                self_e(self_e, node.rhs);
            } else if constexpr (std::is_same_v<T, ExprUnOp>) {
                self_e(self_e, node.operand);
            } else if constexpr (std::is_same_v<T, ExprParen>) {
                self_e(self_e, node.inner);
            } else if constexpr (std::is_same_v<T, ExprCall>) {
                self_e(self_e, node.func);
                for (const auto& a : node.args) self_e(self_e, a);
            } else if constexpr (std::is_same_v<T, ExprMethod>) {
                self_e(self_e, node.obj);
                for (const auto& a : node.args) self_e(self_e, a);
            } else if constexpr (std::is_same_v<T, ExprTable>) {
                for (const auto& fld : node.fields) {
                    if (fld.key) self_e(self_e, fld.key);
                    self_e(self_e, fld.value);
                }
            }
        }, e->data);
    };
    for (const auto& st : blk) {
        std::visit([&](const auto& sd) {
            using S = std::decay_t<decltype(sd)>;
            if constexpr (std::is_same_v<S, StatAssign>) {
                for (const auto& t : sd.lhs) visit_expr(visit_expr, t);
                for (const auto& v : sd.rhs) visit_expr(visit_expr, v);
            } else if constexpr (std::is_same_v<S, StatLocal>) {
                for (const auto& v : sd.values) visit_expr(visit_expr, v);
            } else if constexpr (std::is_same_v<S, StatReturn>) {
                for (const auto& v : sd.values) visit_expr(visit_expr, v);
            } else if constexpr (std::is_same_v<S, StatCall>) {
                visit_expr(visit_expr, sd.expr);
            } else if constexpr (std::is_same_v<S, StatIf>) {
                for (const auto& br : sd.branches) {
                    visit_expr(visit_expr, br.first);
                    collect_nested_closure_vars(br.second, pinned);
                }
                if (sd.else_body) collect_nested_closure_vars(*sd.else_body, pinned);
            } else if constexpr (std::is_same_v<S, StatWhile>) {
                visit_expr(visit_expr, sd.cond);
                collect_nested_closure_vars(sd.body, pinned);
            } else if constexpr (std::is_same_v<S, StatRepeat>) {
                visit_expr(visit_expr, sd.cond);
                collect_nested_closure_vars(sd.body, pinned);
            } else if constexpr (std::is_same_v<S, StatNumFor>) {
                visit_expr(visit_expr, sd.from);
                visit_expr(visit_expr, sd.to);
                if (sd.step) visit_expr(visit_expr, sd.step);
                collect_nested_closure_vars(sd.body, pinned);
            } else if constexpr (std::is_same_v<S, StatGenFor>) {
                for (const auto& it : sd.iters) visit_expr(visit_expr, it);
                collect_nested_closure_vars(sd.body, pinned);
            }
        }, st.data);
    }
}

bool dce_block(Block& blk, std::set<std::string>& live, const std::set<std::string>& pinned) {
    bool changed = false;
    for (size_t idx = blk.size(); idx-- > 0;) {
        Stat& st = blk[idx];
        if (auto* asg = std::get_if<StatAssign>(&st.data)) {
            if (asg->lhs.size() == 1 && asg->rhs.size() == 1) {
                if (const auto* nm = std::get_if<ExprName>(&asg->lhs[0]->data)) {
                    if (!pinned.count(nm->name) && !live.count(nm->name) && expr_is_pure(asg->rhs[0])) {
                        blk.erase(blk.begin() + static_cast<ptrdiff_t>(idx));
                        changed = true;
                        continue;
                    }
                    live.erase(nm->name);
                    collect_expr_reads(asg->rhs[0], live);
                    continue;
                }
            }
            for (const auto& t : asg->lhs) {
                if (const auto* nm = std::get_if<ExprName>(&t->data)) {
                    live.erase(nm->name);
                } else {
                    collect_expr_reads(t, live);
                }
            }
            for (const auto& v : asg->rhs) collect_expr_reads(v, live);
        } else if (auto* rt = std::get_if<StatReturn>(&st.data)) {
            live.clear();
            for (const auto& v : rt->values) collect_expr_reads(v, live);
        } else if (auto* cl = std::get_if<StatCall>(&st.data)) {
            collect_expr_reads(cl->expr, live);
        } else if (auto* iff = std::get_if<StatIf>(&st.data)) {
            std::set<std::string> live_in = iff->else_body ? std::set<std::string>{} : live;
            if (iff->else_body) {
                std::set<std::string> el = live;
                changed |= dce_block(*iff->else_body, el, pinned);
                live_in.insert(el.begin(), el.end());
            }
            for (auto& br : iff->branches) {
                std::set<std::string> bl = live;
                changed |= dce_block(br.second, bl, pinned);
                live_in.insert(bl.begin(), bl.end());
                collect_expr_reads(br.first, live_in);
            }
            live = std::move(live_in);
        } else if (auto* wh = std::get_if<StatWhile>(&st.data)) {
            // Conservatively keep all vars read anywhere inside the loop live.
            collect_expr_reads(wh->cond, live);
            collect_block_reads(wh->body, live);
            std::set<std::string> body_live = live;
            changed |= dce_block(wh->body, body_live, pinned);
            live.insert(body_live.begin(), body_live.end());
        } else if (auto* rp = std::get_if<StatRepeat>(&st.data)) {
            collect_expr_reads(rp->cond, live);
            collect_block_reads(rp->body, live);
            std::set<std::string> body_live = live;
            changed |= dce_block(rp->body, body_live, pinned);
            live.insert(body_live.begin(), body_live.end());
        } else if (auto* nf = std::get_if<StatNumFor>(&st.data)) {
            collect_block_reads(nf->body, live);
            std::set<std::string> body_live = live;
            changed |= dce_block(nf->body, body_live, pinned);
            live.insert(body_live.begin(), body_live.end());
            live.erase(nf->var);
            collect_expr_reads(nf->from, live);
            collect_expr_reads(nf->to, live);
            if (nf->step) collect_expr_reads(nf->step, live);
        } else if (auto* gf = std::get_if<StatGenFor>(&st.data)) {
            collect_block_reads(gf->body, live);
            std::set<std::string> body_live = live;
            changed |= dce_block(gf->body, body_live, pinned);
            live.insert(body_live.begin(), body_live.end());
            for (const auto& v : gf->vars) live.erase(v);
            for (const auto& it : gf->iters) collect_expr_reads(it, live);
        }
    }
    return changed;
}

void eliminate_dead_stores(Block& body, const std::vector<std::string>& upnames) {
    std::set<std::string> pinned(upnames.begin(), upnames.end());
    collect_nested_closure_vars(body, pinned);
    for (int pass = 0; pass < 4; ++pass) {
        std::set<std::string> live;
        if (!dce_block(body, live, pinned)) break;
    }
}

void cleanup_block_for_readability(Block& body) {
    for (int pass = 0; pass < 2; ++pass) {
        strip_dead_after_terminator(body);
        strip_trailing_bare_returns(body);
        collapse_nested_ifs(body);
    }
    // Remove any remaining dead empty single-branch ifs with pure conditions
    auto prune_empty = [&](auto&& self_fn, Block& blk) -> void {
        for (auto& st : blk) {
            for_each_child_block(st, [&](Block& sub) { self_fn(self_fn, sub); });
        }
        blk.erase(std::remove_if(blk.begin(), blk.end(), [](const Stat& st) {
            if (const auto* iff = std::get_if<StatIf>(&st.data)) {
                return iff->branches.size() == 1 && iff->branches[0].second.empty() && !iff->else_body &&
                       expr_is_pure(iff->branches[0].first);
            }
            return false;
        }), blk.end());
    };
    prune_empty(prune_empty, body);
}

std::shared_ptr<FuncBody> decompile_proto(
    const Proto& proto,
    const std::vector<std::string>& upnames) {

    auto fb = std::make_shared<FuncBody>();
    fb->has_vararg = (proto.is_vararg != 0);
    fb->debug_name = proto.debug_name;

    DecompContext ctx{proto, upnames, {}, {}, {}};
    for (const auto& lv : proto.locals) {
        if (lv.reg && !lv.name.empty() && is_lua_ident(lv.name)) {
            if (ctx.debug_names.find(*lv.reg) == ctx.debug_names.end()) {
                ctx.debug_names[*lv.reg] = lv.name;
            }
        }
    }
    ctx.init_reg_names();

    for (uint8_t p = 0; p < proto.numparams; ++p) {
        fb->params.push_back(ctx.reg_name(p));
    }

    Decoded d = decode_luau_ir(proto);
    FlowGraph flow = FlowGraph::build(proto, d);

    std::vector<LiftedBlock> blocks(flow.nodes.size());
    for (size_t b = 0; b < flow.nodes.size(); ++b) {
        if (!flow.nodes[b].reachable) continue;
        lift_block(proto, d, ctx, flow.nodes[b], blocks[b]);
        fold_block_temps(blocks[b]);
    }

    Block body;
    if (!try_emit_structured(flow, blocks, ctx, body)) {
        body = emit_flat(flow, blocks, ctx);
    }

    prune_labels(body);
    luau_continue(body);
    recover_luau_exprs(body);
    simplify_negations(body);
    fold_call_temps(body);
    reconstruct_table_literals(body);
    // __pc dispatch-loop wrapper removed for cleaner output.
    // First turn `goto L_ret` (targeting a bare return) into real `return`,
    // then drop remaining labels/gotos and any resulting empty `if ... then end`.
    if (has_goto_or_label(body)) {
        std::set<std::string> return_labels;
        for (size_t i = 0; i + 1 < body.size(); ++i) {
            if (const auto* lbl = std::get_if<StatLabel>(&body[i].data)) {
                if (const auto* rt = std::get_if<StatReturn>(&body[i + 1].data); rt && rt->values.empty()) {
                    return_labels.insert(lbl->label);
                }
            }
        }
        auto clean_gotos = [&](auto&& self_fn, Block& blk) -> void {
            for (size_t i = 0; i < blk.size(); ++i) {
                if (auto* gt = std::get_if<StatGoto>(&blk[i].data); gt && return_labels.count(gt->label)) {
                    blk[i] = Stat::ret();
                    continue;
                }
                for_each_child_block(blk[i], [&](Block& sub) { self_fn(self_fn, sub); });
            }
            blk.erase(std::remove_if(blk.begin(), blk.end(), [](const Stat& s) {
                if (std::holds_alternative<StatLabel>(s.data) || std::holds_alternative<StatGoto>(s.data)) {
                    return true;
                }
                if (const auto* iff = std::get_if<StatIf>(&s.data)) {
                    if (iff->branches.size() == 1 && iff->branches[0].second.empty() && !iff->else_body) {
                        return true;
                    }
                }
                return false;
            }), blk.end());
        };
        clean_gotos(clean_gotos, body);
    }

    cleanup_block_for_readability(body);
    eliminate_dead_stores(body, upnames);
    cleanup_block_for_readability(body);

    // Declare locals cleanly at first top-level assignment when safe, hoisting nested ones.
    std::set<std::string> skip(fb->params.begin(), fb->params.end());
    for (const auto& u : upnames) skip.insert(u);
    skip.insert("__pc");
    emit_scoped_locals(body, skip);

    fb->body = std::move(body);
    return fb;
}

} // namespace

std::string flow_dot(const Proto& proto) {
    Decoded d = decode_luau_ir(proto);
    FlowGraph flow = FlowGraph::build(proto, d);
    return flow.to_dot();
}

Block decompile_to_block(const Proto& proto, const DecompileOptions& /*opts*/) {
    auto fb = decompile_proto(proto, {});
    apply_semantic_naming(fb->body);
    return std::move(fb->body);
}

std::string decompile(const Proto& proto, const DecompileOptions& opts) {
    Block b = decompile_to_block(proto, opts);
    return print_block(b, 0);
}

} // namespace luau_dec
