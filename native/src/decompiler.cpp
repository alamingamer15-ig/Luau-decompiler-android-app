#include "luau_dec/decompiler.hpp"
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

    std::string reg_name(Reg r) const {
        auto it = debug_names.find(r);
        if (it != debug_names.end() && is_lua_ident(it->second)) return it->second;
        if (r < proto.numparams) return "a" + std::to_string(r + 1);
        return "v" + std::to_string(r);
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
                        for (uint32_t key_k : tc->keys) {
                            auto ke = constant_to_expr(proto, key_k);
                            if (const auto* ks = std::get_if<ExprStr>(&ke->data); ks && is_lua_ident(ks->bytes)) {
                                fields.push_back(TableField::name_field(ks->bytes, Expr::nil()));
                            } else {
                                fields.push_back(TableField::index_field(ke, Expr::nil()));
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
                    } else {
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
                    } else {
                        args.push_back(Expr::vararg());
                    }
                    call_expr = Expr::call(ctx.reg_expr(op.a), std::move(args));
                }

                if (!op.nret || *op.nret == 1) {
                    if (op.nret && *op.nret == 0) {
                        out.stmts.push_back(Stat::call(std::move(call_expr)));
                    } else {
                        emit_assign(op.a, std::move(call_expr));
                    }
                } else if (*op.nret == 0) {
                    out.stmts.push_back(Stat::call(std::move(call_expr)));
                } else {
                    std::vector<ExprPtr> lhs;
                    for (uint16_t i = 0; i < *op.nret; ++i) {
                        lhs.push_back(ctx.reg_expr(op.a + i));
                    }
                    out.stmts.push_back(Stat::assign(std::move(lhs), {std::move(call_expr)}));
                }
            } else if constexpr (std::is_same_v<T, InsVarArg>) {
                if (!op.n || *op.n == 1) {
                    emit_assign(op.a, Expr::vararg());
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
            } else {
                vals.push_back(Expr::vararg());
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
        if (!lname || lname->name.size() < 2 || lname->name[0] != 'v') { ++i; continue; }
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
        if (!folded) ++i;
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
bool luau_dispatch(Block& b) {
    bool any_label = false;
    for (const auto& s : b) {
        if (std::holds_alternative<StatLabel>(s.data)) { any_label = true; break; }
    }
    if (!any_label) return false;

    size_t first = 0;
    while (first < b.size() && std::holds_alternative<StatLocal>(b[first].data)) ++first;

    Block prologue(b.begin(), b.begin() + static_cast<ptrdiff_t>(first));
    std::vector<std::pair<std::string, Block>> segments;
    segments.push_back({"@entry", {}});
    for (size_t i = first; i < b.size(); ++i) {
        if (const auto* l = std::get_if<StatLabel>(&b[i].data)) {
            segments.push_back({l->label, {}});
        } else {
            segments.back().second.push_back(std::move(b[i]));
        }
    }

    std::map<std::string, int64_t> ids;
    for (size_t i = 0; i < segments.size(); ++i) {
        ids[segments[i].first] = static_cast<int64_t>(i) + 1;
    }

    auto redirect = [&](auto&& self, Block& blk) -> void {
        Block out;
        for (auto& s : blk) {
            if (const auto* g = std::get_if<StatGoto>(&s.data); g && g->label != CONTINUE_LABEL) {
                auto it = ids.find(g->label);
                if (it != ids.end()) {
                    out.push_back(Stat::assign({Expr::name("__pc")}, {Expr::integer(it->second)}));
                    out.push_back(Stat::cont());
                    continue;
                }
            }
            for_each_child_block(s, [&](Block& c) { self(self, c); });
            out.push_back(std::move(s));
        }
        blk = std::move(out);
    };

    std::vector<std::pair<ExprPtr, Block>> branches;
    for (size_t i = 0; i < segments.size(); ++i) {
        redirect(redirect, segments[i].second);
        // If segment doesn't end with return/continue/break, fall into next segment or break.
        auto& body = segments[i].second;
        bool ends_term = !body.empty() && (
            std::holds_alternative<StatReturn>(body.back().data) ||
            std::holds_alternative<StatContinue>(body.back().data) ||
            std::holds_alternative<StatBreak>(body.back().data));
        if (!ends_term) {
            if (i + 1 < segments.size()) {
                body.push_back(Stat::assign({Expr::name("__pc")}, {Expr::integer(static_cast<int64_t>(i) + 2)}));
                body.push_back(Stat::cont());
            } else {
                body.push_back(Stat::brk());
            }
        }
        branches.push_back({Expr::binop(BinOp::Eq, Expr::name("__pc"), Expr::integer(static_cast<int64_t>(i) + 1)), std::move(body)});
    }

    b = std::move(prologue);
    b.push_back(Stat::local({"__pc"}, {Expr::integer(1)}));
    b.push_back(Stat::while_loop(Expr::boolean(true), {Stat::if_stmt(std::move(branches))}));
    return true;
}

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

// Structured recursive emitter for common Luau patterns (if/else, numeric for, generic for).
bool try_emit_structured(
    const FlowGraph& flow,
    const std::vector<LiftedBlock>& blocks,
    const DecompContext& ctx,
    Block& out) {

    std::unordered_set<size_t> visited;

    auto emit_range = [&](auto&& self, size_t b, size_t stop, Block& dst) -> bool {
        while (b != INVALID_BLK && b != stop) {
            if (b >= flow.nodes.size() || !flow.nodes[b].reachable) return true;
            if (visited.count(b)) return false; // back-edge or shared join not handled -> fallback to flat
            visited.insert(b);

            const auto& node = flow.nodes[b];
            const auto& lb = blocks[b];

            // Emit block body
            for (const auto& s : lb.stmts) dst.push_back(s);

            if (node.term == TermKind::Return || node.term == TermKind::Exit) {
                return true;
            }
            if (node.term == TermKind::Goto) {
                if (node.succs.empty()) return true;
                b = node.succs[0];
                continue;
            }
            if (node.term == TermKind::ForPrep && node.succs.size() == 1 && lb.for_init && lb.for_base) {
                // Recognize numeric for pattern: ForPrep -> ForLoop -> [body, exit]
                size_t loop_hdr = node.succs[0];
                if (loop_hdr < flow.nodes.size() && flow.nodes[loop_hdr].term == TermKind::ForLoop &&
                    flow.nodes[loop_hdr].succs.size() == 2) {
                    size_t body_start = flow.nodes[loop_hdr].succs[0];
                    size_t after_loop = flow.nodes[loop_hdr].succs[1];
                    visited.insert(loop_hdr);

                    std::string var_name = ctx.reg_name((*lb.for_init)[0]);
                    ExprPtr from_e = ctx.reg_expr((*lb.for_init)[0]);
                    ExprPtr to_e = ctx.reg_expr((*lb.for_init)[1]);
                    ExprPtr step_e = ctx.reg_expr((*lb.for_init)[2]);

                    // Pop initializing assignments for the loop registers if at tail of dst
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
                    // Hide default step `1`
                    if (const auto* si = std::get_if<ExprInt>(&step_e->data); si && si->val == 1) {
                        step_e.reset();
                    }

                    Block body_blk;
                    // Body loops back to loop_hdr
                    if (!self(self, body_start, loop_hdr, body_blk)) return false;
                    dst.push_back(Stat::num_for(var_name, from_e, to_e, step_e, std::move(body_blk)));
                    b = after_loop;
                    continue;
                }
                return false;
            }
            if (node.term == TermKind::Branch && node.succs.size() == 2) {
                size_t t_blk = node.succs[0];
                size_t f_blk = node.succs[1];

                // Simple if (cond) then { f_blk } end -> when t_blk is a merge point dominated by b
                if (flow.dominates(b, f_blk) && flow.dominates(b, t_blk)) {
                    // Find immediate post-join candidate (t_blk if f_blk ends at t_blk)
                    Block then_body;
                    auto save = visited;
                    if (self(self, f_blk, t_blk, then_body)) {
                        dst.push_back(Stat::if_stmt({{negate_expr(lb.cond), std::move(then_body)}}));
                        b = t_blk;
                        continue;
                    }
                    visited = save;
                    Block else_body;
                    if (self(self, t_blk, f_blk, else_body)) {
                        dst.push_back(Stat::if_stmt({{lb.cond ? lb.cond : Expr::boolean(true), std::move(else_body)}}));
                        b = f_blk;
                        continue;
                    }
                    visited = save;
                }
                return false;
            }
            return false;
        }
        return true;
    };

    return emit_range(emit_range, flow.entry, INVALID_BLK, out);
}

std::shared_ptr<FuncBody> decompile_proto(
    const Proto& proto,
    const std::vector<std::string>& upnames) {

    auto fb = std::make_shared<FuncBody>();
    fb->has_vararg = (proto.is_vararg != 0);

    DecompContext ctx{proto, upnames, {}, {}};
    for (const auto& lv : proto.locals) {
        if (lv.reg && !lv.name.empty() && is_lua_ident(lv.name)) {
            if (ctx.debug_names.find(*lv.reg) == ctx.debug_names.end()) {
                ctx.debug_names[*lv.reg] = lv.name;
            }
        }
    }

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
    if (has_goto_or_label(body)) {
        luau_dispatch(body);
    }

    // Declare locals for variables assigned in the function that aren't parameters or upvalues.
    std::set<std::string> skip(fb->params.begin(), fb->params.end());
    for (const auto& u : upnames) skip.insert(u);
    skip.insert("__pc");
    std::vector<std::string> local_order;
    std::set<std::string> seen;
    collect_assigned_vars(body, skip, local_order, seen);
    if (!local_order.empty()) {
        // Group initial local declaration at top of function (clean & always valid in Luau).
        body.insert(body.begin(), Stat::local(std::move(local_order)));
    }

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
    return std::move(fb->body);
}

std::string decompile(const Proto& proto, const DecompileOptions& opts) {
    Block b = decompile_to_block(proto, opts);
    return print_block(b, 0);
}

} // namespace luau_dec
