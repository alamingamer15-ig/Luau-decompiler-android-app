#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace luau_dec {

struct Expr;
struct Stat;
struct FuncBody;
struct TableField;

using ExprPtr = std::shared_ptr<Expr>;
using Block = std::vector<Stat>;

enum class BinOp {
    Or,
    And,
    Lt, Gt, Le, Ge, Ne, Eq,
    BOr,
    BXor,
    BAnd,
    Shl, Shr,
    Concat,
    Add, Sub,
    Mul, Div, IDiv, Mod,
    Pow,
};

inline uint8_t binop_prec(BinOp op) {
    switch (op) {
        case BinOp::Or: return 1;
        case BinOp::And: return 2;
        case BinOp::Lt: case BinOp::Gt: case BinOp::Le:
        case BinOp::Ge: case BinOp::Ne: case BinOp::Eq: return 3;
        case BinOp::BOr: return 4;
        case BinOp::BXor: return 5;
        case BinOp::BAnd: return 6;
        case BinOp::Shl: case BinOp::Shr: return 7;
        case BinOp::Concat: return 8;
        case BinOp::Add: case BinOp::Sub: return 9;
        case BinOp::Mul: case BinOp::Div: case BinOp::IDiv: case BinOp::Mod: return 10;
        case BinOp::Pow: return 12;
    }
    return 0;
}

inline bool binop_right_assoc(BinOp op) {
    return op == BinOp::Pow || op == BinOp::Concat;
}

inline const char* binop_sym(BinOp op) {
    switch (op) {
        case BinOp::Or: return "or";
        case BinOp::And: return "and";
        case BinOp::Lt: return "<";
        case BinOp::Gt: return ">";
        case BinOp::Le: return "<=";
        case BinOp::Ge: return ">=";
        case BinOp::Ne: return "~=";
        case BinOp::Eq: return "==";
        case BinOp::BOr: return "|";
        case BinOp::BXor: return "~";
        case BinOp::BAnd: return "&";
        case BinOp::Shl: return "<<";
        case BinOp::Shr: return ">>";
        case BinOp::Concat: return "..";
        case BinOp::Add: return "+";
        case BinOp::Sub: return "-";
        case BinOp::Mul: return "*";
        case BinOp::Div: return "/";
        case BinOp::IDiv: return "//";
        case BinOp::Mod: return "%";
        case BinOp::Pow: return "^";
    }
    return "?";
}

enum class UnOp {
    Neg,
    Not,
    Len,
    BNot,
};

inline const char* unop_sym(UnOp op) {
    switch (op) {
        case UnOp::Neg: return "-";
        case UnOp::Not: return "not";
        case UnOp::Len: return "#";
        case UnOp::BNot: return "~";
    }
    return "?";
}

// Expression variants
struct ExprNil {};
struct ExprTrue {};
struct ExprFalse {};
struct ExprInt { int64_t val = 0; };
struct ExprFloat { double val = 0.0; };
struct ExprStr { std::string bytes; };
struct ExprVararg {};
struct ExprName { std::string name; };
struct ExprIndex { ExprPtr table; ExprPtr key; };
struct ExprBinOp { BinOp op; ExprPtr lhs; ExprPtr rhs; };
struct ExprUnOp { UnOp op; ExprPtr operand; };
struct ExprCall { ExprPtr func; std::vector<ExprPtr> args; };
struct ExprFunc { std::shared_ptr<FuncBody> body; };
struct ExprTable { std::vector<TableField> fields; };
struct ExprParen { ExprPtr inner; };
struct ExprMethod { ExprPtr obj; std::string method; std::vector<ExprPtr> args; };

using ExprData = std::variant<
    ExprNil,
    ExprTrue,
    ExprFalse,
    ExprInt,
    ExprFloat,
    ExprStr,
    ExprVararg,
    ExprName,
    ExprIndex,
    ExprBinOp,
    ExprUnOp,
    ExprCall,
    ExprFunc,
    ExprTable,
    ExprParen,
    ExprMethod
>;

struct Expr {
    ExprData data = ExprNil{};

    static ExprPtr nil() { return std::make_shared<Expr>(Expr{ExprNil{}}); }
    static ExprPtr boolean(bool b) { return b ? std::make_shared<Expr>(Expr{ExprTrue{}}) : std::make_shared<Expr>(Expr{ExprFalse{}}); }
    static ExprPtr integer(int64_t v) { return std::make_shared<Expr>(Expr{ExprInt{v}}); }
    static ExprPtr floating(double v) { return std::make_shared<Expr>(Expr{ExprFloat{v}}); }
    static ExprPtr str(std::string s) { return std::make_shared<Expr>(Expr{ExprStr{std::move(s)}}); }
    static ExprPtr vararg() { return std::make_shared<Expr>(Expr{ExprVararg{}}); }
    static ExprPtr name(std::string n) { return std::make_shared<Expr>(Expr{ExprName{std::move(n)}}); }
    static ExprPtr index(ExprPtr t, ExprPtr k) { return std::make_shared<Expr>(Expr{ExprIndex{std::move(t), std::move(k)}}); }
    static ExprPtr binop(BinOp op, ExprPtr l, ExprPtr r) { return std::make_shared<Expr>(Expr{ExprBinOp{op, std::move(l), std::move(r)}}); }
    static ExprPtr unop(UnOp op, ExprPtr o) { return std::make_shared<Expr>(Expr{ExprUnOp{op, std::move(o)}}); }
    static ExprPtr call(ExprPtr f, std::vector<ExprPtr> a) { return std::make_shared<Expr>(Expr{ExprCall{std::move(f), std::move(a)}}); }
    static ExprPtr func(std::shared_ptr<FuncBody> b) { return std::make_shared<Expr>(Expr{ExprFunc{std::move(b)}}); }
    static ExprPtr table(std::vector<TableField> fields = {}) { return std::make_shared<Expr>(Expr{ExprTable{std::move(fields)}}); }
    static ExprPtr paren(ExprPtr inner) { return std::make_shared<Expr>(Expr{ExprParen{std::move(inner)}}); }
    static ExprPtr method(ExprPtr obj, std::string m, std::vector<ExprPtr> a) {
        return std::make_shared<Expr>(Expr{ExprMethod{std::move(obj), std::move(m), std::move(a)}});
    }

    bool is_literal() const {
        return std::holds_alternative<ExprNil>(data) ||
               std::holds_alternative<ExprTrue>(data) ||
               std::holds_alternative<ExprFalse>(data) ||
               std::holds_alternative<ExprInt>(data) ||
               std::holds_alternative<ExprFloat>(data) ||
               std::holds_alternative<ExprStr>(data);
    }
};

struct TableField {
    enum class Kind { Index, Name, Value } kind = Kind::Value;
    std::string name;
    ExprPtr key;
    ExprPtr value;

    static TableField index_field(ExprPtr k, ExprPtr v) { return TableField{Kind::Index, {}, std::move(k), std::move(v)}; }
    static TableField name_field(std::string n, ExprPtr v) { return TableField{Kind::Name, std::move(n), {}, std::move(v)}; }
    static TableField value_field(ExprPtr v) { return TableField{Kind::Value, {}, {}, std::move(v)}; }
};

struct FuncBody {
    std::vector<std::string> params;
    bool has_vararg = false;
    std::string debug_name;
    std::optional<std::string> vararg_name;
    Block body;
};

// Statement variants
struct StatAssign { std::vector<ExprPtr> lhs; std::vector<ExprPtr> rhs; };
struct StatLocal { std::vector<std::string> names; std::vector<ExprPtr> values; };
struct StatDo { Block body; };
struct StatWhile { ExprPtr cond; Block body; };
struct StatRepeat { Block body; ExprPtr cond; };
struct StatIf {
    std::vector<std::pair<ExprPtr, Block>> branches;
    std::optional<Block> else_body;
};
struct StatNumFor {
    std::string var;
    ExprPtr from;
    ExprPtr to;
    ExprPtr step; // may be null
    Block body;
};
struct StatGenFor {
    std::vector<std::string> vars;
    std::vector<ExprPtr> iters;
    Block body;
};
struct StatReturn { std::vector<ExprPtr> values; };
struct StatBreak {};
struct StatContinue {};
struct StatGoto { std::string label; };
struct StatLabel { std::string label; };
struct StatCall { ExprPtr expr; };

using StatData = std::variant<
    StatAssign,
    StatLocal,
    StatDo,
    StatWhile,
    StatRepeat,
    StatIf,
    StatNumFor,
    StatGenFor,
    StatReturn,
    StatBreak,
    StatContinue,
    StatGoto,
    StatLabel,
    StatCall
>;

struct Stat {
    StatData data = StatBreak{};

    static Stat assign(std::vector<ExprPtr> lhs, std::vector<ExprPtr> rhs) { return Stat{StatAssign{std::move(lhs), std::move(rhs)}}; }
    static Stat local(std::vector<std::string> names, std::vector<ExprPtr> vals = {}) { return Stat{StatLocal{std::move(names), std::move(vals)}}; }
    static Stat do_block(Block b) { return Stat{StatDo{std::move(b)}}; }
    static Stat while_loop(ExprPtr c, Block b) { return Stat{StatWhile{std::move(c), std::move(b)}}; }
    static Stat repeat_loop(Block b, ExprPtr c) { return Stat{StatRepeat{std::move(b), std::move(c)}}; }
    static Stat if_stmt(std::vector<std::pair<ExprPtr, Block>> br, std::optional<Block> el = std::nullopt) {
        return Stat{StatIf{std::move(br), std::move(el)}};
    }
    static Stat num_for(std::string var, ExprPtr from, ExprPtr to, ExprPtr step, Block b) {
        return Stat{StatNumFor{std::move(var), std::move(from), std::move(to), std::move(step), std::move(b)}};
    }
    static Stat gen_for(std::vector<std::string> vars, std::vector<ExprPtr> iters, Block b) {
        return Stat{StatGenFor{std::move(vars), std::move(iters), std::move(b)}};
    }
    static Stat ret(std::vector<ExprPtr> vals = {}) { return Stat{StatReturn{std::move(vals)}}; }
    static Stat brk() { return Stat{StatBreak{}}; }
    static Stat cont() { return Stat{StatContinue{}}; }
    static Stat goto_label(std::string l) { return Stat{StatGoto{std::move(l)}}; }
    static Stat label(std::string l) { return Stat{StatLabel{std::move(l)}}; }
    static Stat call(ExprPtr e) { return Stat{StatCall{std::move(e)}}; }
};

inline constexpr const char* CONTINUE_LABEL = "@continue";

} // namespace luau_dec
