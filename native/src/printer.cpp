#include "luau_dec/printer.hpp"

#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace luau_dec {

bool is_lua_keyword(const std::string& s) {
    static const std::unordered_set<std::string> kws = {
        "and", "break", "do", "else", "elseif", "end", "false", "for",
        "function", "goto", "if", "in", "local", "nil", "not", "or",
        "repeat", "return", "then", "true", "until", "while",
    };
    return kws.count(s) > 0;
}

bool is_lua_ident(const std::string& s) {
    if (s.empty() || is_lua_keyword(s)) return false;
    unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (!std::isalpha(c0) && c0 != '_') return false;
    for (unsigned char c : s) {
        if (!std::isalnum(c) && c != '_') return false;
    }
    return true;
}

bool is_valid_lvalue(const Expr& e) {
    return std::holds_alternative<ExprName>(e.data) ||
           std::holds_alternative<ExprIndex>(e.data);
}

std::string lua_string_literal(const std::string& bytes) {
    std::string out;
    out.reserve(bytes.size() + 2);
    out.push_back('"');
    for (unsigned char b : bytes) {
        switch (b) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\a': out += "\\a"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\v': out += "\\v"; break;
            default:
                if (b >= 0x20 && b <= 0x7E) {
                    out.push_back(static_cast<char>(b));
                } else {
                    static constexpr char hex[] = "0123456789abcdef";
                    out += "\\x";
                    out.push_back(hex[(b >> 4) & 0xF]);
                    out.push_back(hex[b & 0xF]);
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

namespace {

std::string indent_str(size_t level) {
    return std::string(level * 2, ' ');
}

void write_expr(const Expr& e, size_t indent, std::string& out);
void write_block(const Block& b, size_t indent, std::string& out);

void write_float(double f, std::string& out) {
    if (std::isnan(f)) {
        out += "(0/0)";
    } else if (std::isinf(f)) {
        out += f > 0 ? "(1/0)" : "(-1/0)";
    } else if (f == 0.0 && std::signbit(f)) {
        out += "-0.0";
    } else {
        std::ostringstream oss;
        oss << std::setprecision(15) << f;
        out += oss.str();
    }
}

bool needs_paren_as_callee(const Expr& e) {
    return !std::holds_alternative<ExprName>(e.data) &&
           !std::holds_alternative<ExprIndex>(e.data) &&
           !std::holds_alternative<ExprCall>(e.data) &&
           !std::holds_alternative<ExprMethod>(e.data) &&
           !std::holds_alternative<ExprParen>(e.data);
}

void write_child_binop(const Expr& child, uint8_t parent_prec, bool is_right, bool right_assoc, size_t indent, std::string& out) {
    bool wrap = false;
    if (const auto* b = std::get_if<ExprBinOp>(&child.data)) {
        uint8_t cp = binop_prec(b->op);
        if (cp < parent_prec) wrap = true;
        else if (cp == parent_prec) {
            wrap = right_assoc ? !is_right : is_right;
        }
    } else if (std::holds_alternative<ExprUnOp>(child.data)) {
        if (parent_prec > 11) wrap = true; // ^ binds tighter than unary
    }
    if (wrap) out.push_back('(');
    write_expr(child, indent, out);
    if (wrap) out.push_back(')');
}

void write_func_body(const FuncBody& fb, size_t indent, std::string& out) {
    out += "(";
    for (size_t i = 0; i < fb.params.size(); ++i) {
        if (i > 0) out += ", ";
        out += fb.params[i];
    }
    if (fb.has_vararg) {
        if (!fb.params.empty()) out += ", ";
        out += "...";
        if (fb.vararg_name) out += *fb.vararg_name;
    }
    out += ")\n";
    write_block(fb.body, indent + 1, out);
    out += indent_str(indent) + "end";
}

void write_expr(const Expr& e, size_t indent, std::string& out) {
    std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprNil>) {
            out += "nil";
        } else if constexpr (std::is_same_v<T, ExprTrue>) {
            out += "true";
        } else if constexpr (std::is_same_v<T, ExprFalse>) {
            out += "false";
        } else if constexpr (std::is_same_v<T, ExprInt>) {
            out += std::to_string(node.val);
        } else if constexpr (std::is_same_v<T, ExprFloat>) {
            write_float(node.val, out);
        } else if constexpr (std::is_same_v<T, ExprStr>) {
            out += lua_string_literal(node.bytes);
        } else if constexpr (std::is_same_v<T, ExprVararg>) {
            out += "...";
        } else if constexpr (std::is_same_v<T, ExprName>) {
            out += node.name;
        } else if constexpr (std::is_same_v<T, ExprParen>) {
            out.push_back('(');
            if (node.inner) write_expr(*node.inner, indent, out);
            out.push_back(')');
        } else if constexpr (std::is_same_v<T, ExprIndex>) {
            bool wrap_t = needs_paren_as_callee(*node.table);
            if (wrap_t) out.push_back('(');
            write_expr(*node.table, indent, out);
            if (wrap_t) out.push_back(')');
            if (const auto* ks = std::get_if<ExprStr>(&node.key->data); ks && is_lua_ident(ks->bytes)) {
                out.push_back('.');
                out += ks->bytes;
            } else {
                out.push_back('[');
                write_expr(*node.key, indent, out);
                out.push_back(']');
            }
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            uint8_t p = binop_prec(node.op);
            bool ra = binop_right_assoc(node.op);
            write_child_binop(*node.lhs, p, false, ra, indent, out);
            out.push_back(' ');
            out += binop_sym(node.op);
            out.push_back(' ');
            write_child_binop(*node.rhs, p, true, ra, indent, out);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            out += unop_sym(node.op);
            bool need_space = (node.op == UnOp::Not) ||
                              (node.op == UnOp::Neg && std::holds_alternative<ExprUnOp>(node.operand->data));
            bool wrap = std::holds_alternative<ExprBinOp>(node.operand->data);
            if (need_space && !wrap) out.push_back(' ');
            if (wrap) out.push_back('(');
            write_expr(*node.operand, indent, out);
            if (wrap) out.push_back(')');
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            bool wrap_f = needs_paren_as_callee(*node.func);
            if (wrap_f) out.push_back('(');
            write_expr(*node.func, indent, out);
            if (wrap_f) out.push_back(')');
            out.push_back('(');
            for (size_t i = 0; i < node.args.size(); ++i) {
                if (i > 0) out += ", ";
                write_expr(*node.args[i], indent, out);
            }
            out.push_back(')');
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            bool wrap_o = needs_paren_as_callee(*node.obj);
            if (wrap_o) out.push_back('(');
            write_expr(*node.obj, indent, out);
            if (wrap_o) out.push_back(')');
            out.push_back(':');
            out += node.method;
            out.push_back('(');
            for (size_t i = 0; i < node.args.size(); ++i) {
                if (i > 0) out += ", ";
                write_expr(*node.args[i], indent, out);
            }
            out.push_back(')');
        } else if constexpr (std::is_same_v<T, ExprFunc>) {
            out += "function";
            write_func_body(*node.body, indent, out);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            if (node.fields.empty()) {
                out += "{}";
                return;
            }
            out += "{ ";
            for (size_t i = 0; i < node.fields.size(); ++i) {
                if (i > 0) out += ", ";
                const auto& f = node.fields[i];
                if (f.kind == TableField::Kind::Name) {
                    out += f.name + " = ";
                    write_expr(*f.value, indent, out);
                } else if (f.kind == TableField::Kind::Index) {
                    out += "[";
                    write_expr(*f.key, indent, out);
                    out += "] = ";
                    write_expr(*f.value, indent, out);
                } else {
                    write_expr(*f.value, indent, out);
                }
            }
            out += " }";
        }
    }, e.data);
}

void write_expr_list(const std::vector<ExprPtr>& list, size_t indent, std::string& out) {
    for (size_t i = 0; i < list.size(); ++i) {
        if (i > 0) out += ", ";
        write_expr(*list[i], indent, out);
    }
}

void write_stat(const Stat& s, size_t indent, std::string& out) {
    std::string ind = indent_str(indent);
    std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, StatAssign>) {
            if (node.lhs.size() == 1 && node.rhs.size() == 1 &&
                node.lhs[0] && node.rhs[0] &&
                std::holds_alternative<ExprName>(node.lhs[0]->data) &&
                std::holds_alternative<ExprFunc>(node.rhs[0]->data)) {
                const auto& fn = std::get<ExprFunc>(node.rhs[0]->data);
                if (fn.body) {
                    out += ind + "function " + std::get<ExprName>(node.lhs[0]->data).name;
                    write_func_body(*fn.body, indent, out);
                    out.push_back('\n');
                    return;
                }
            }
            out += ind;
            write_expr_list(node.lhs, indent, out);
            out += " = ";
            write_expr_list(node.rhs, indent, out);
            out.push_back('\n');
        } else if constexpr (std::is_same_v<T, StatLocal>) {
            if (node.names.size() == 1 && node.values.size() == 1 &&
                node.values[0] && std::holds_alternative<ExprFunc>(node.values[0]->data)) {
                const auto& fn = std::get<ExprFunc>(node.values[0]->data);
                if (fn.body) {
                    out += ind + "local function " + node.names[0];
                    write_func_body(*fn.body, indent, out);
                    out.push_back('\n');
                    return;
                }
            }
            out += ind + "local ";
            for (size_t i = 0; i < node.names.size(); ++i) {
                if (i > 0) out += ", ";
                out += node.names[i];
            }
            if (!node.values.empty()) {
                out += " = ";
                write_expr_list(node.values, indent, out);
            }
            out.push_back('\n');
        } else if constexpr (std::is_same_v<T, StatDo>) {
            out += ind + "do\n";
            write_block(node.body, indent + 1, out);
            out += ind + "end\n";
        } else if constexpr (std::is_same_v<T, StatWhile>) {
            out += ind + "while ";
            write_expr(*node.cond, indent, out);
            out += " do\n";
            write_block(node.body, indent + 1, out);
            out += ind + "end\n";
        } else if constexpr (std::is_same_v<T, StatRepeat>) {
            out += ind + "repeat\n";
            write_block(node.body, indent + 1, out);
            out += ind + "until ";
            write_expr(*node.cond, indent, out);
            out.push_back('\n');
        } else if constexpr (std::is_same_v<T, StatIf>) {
            for (size_t i = 0; i < node.branches.size(); ++i) {
                out += ind + (i == 0 ? "if " : "elseif ");
                write_expr(*node.branches[i].first, indent, out);
                out += " then\n";
                write_block(node.branches[i].second, indent + 1, out);
            }
            if (node.else_body) {
                out += ind + "else\n";
                write_block(*node.else_body, indent + 1, out);
            }
            out += ind + "end\n";
        } else if constexpr (std::is_same_v<T, StatNumFor>) {
            out += ind + "for " + node.var + " = ";
            write_expr(*node.from, indent, out);
            out += ", ";
            write_expr(*node.to, indent, out);
            if (node.step) {
                out += ", ";
                write_expr(*node.step, indent, out);
            }
            out += " do\n";
            write_block(node.body, indent + 1, out);
            out += ind + "end\n";
        } else if constexpr (std::is_same_v<T, StatGenFor>) {
            out += ind + "for ";
            for (size_t i = 0; i < node.vars.size(); ++i) {
                if (i > 0) out += ", ";
                out += node.vars[i];
            }
            out += " in ";
            write_expr_list(node.iters, indent, out);
            out += " do\n";
            write_block(node.body, indent + 1, out);
            out += ind + "end\n";
        } else if constexpr (std::is_same_v<T, StatReturn>) {
            out += ind + "return";
            if (!node.values.empty()) {
                out.push_back(' ');
                write_expr_list(node.values, indent, out);
            }
            out.push_back('\n');
        } else if constexpr (std::is_same_v<T, StatBreak>) {
            out += ind + "break\n";
        } else if constexpr (std::is_same_v<T, StatContinue>) {
            out += ind + "continue\n";
        } else if constexpr (std::is_same_v<T, StatGoto>) {
            if (node.label == CONTINUE_LABEL) {
                out += ind + "continue\n";
            } else {
                out += ind + "goto " + node.label + "\n";
            }
        } else if constexpr (std::is_same_v<T, StatLabel>) {
            out += ind + "::" + node.label + "::\n";
        } else if constexpr (std::is_same_v<T, StatCall>) {
            out += ind;
            write_expr(*node.expr, indent, out);
            out.push_back('\n');
        }
    }, s.data);
}

void write_block(const Block& b, size_t indent, std::string& out) {
    for (const auto& s : b) {
        write_stat(s, indent, out);
    }
}

} // namespace

std::string expr_str(const Expr& e) {
    std::string out;
    write_expr(e, 0, out);
    return out;
}

std::string print_block(const Block& block, size_t indent) {
    std::string out;
    write_block(block, indent, out);
    return out;
}

} // namespace luau_dec
