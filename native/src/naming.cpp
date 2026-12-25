#include "luau_dec/naming.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace luau_dec {

namespace {

bool is_lua_keyword(std::string_view s) {
    static const std::unordered_set<std::string_view> kKeywords = {
        "and", "break", "continue", "do", "else", "elseif", "end",
        "false", "for", "function", "goto", "if", "in", "local",
        "nil", "not", "or", "repeat", "return", "then", "true",
        "until", "while",
    };
    return kKeywords.count(s) > 0;
}

bool is_valid_luau_ident(std::string_view s) {
    if (s.empty() || is_lua_keyword(s)) return false;
    unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (!(std::isalpha(c0) || c0 == '_')) return false;
    for (char ch : s) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (!(std::isalnum(c) || c == '_')) return false;
    }
    return true;
}

// Matches compiler-generated placeholder names like v0, v1, v42.
bool is_generic_var_name(std::string_view s) {
    if (s.size() < 2 || s[0] != 'v') return false;
    for (size_t i = 1; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    return true;
}

std::string to_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

// Normalizes a raw identifier or label into PascalCase suitable for a Luau identifier.
// Examples: "part" -> "Part", "field_of_view" -> "FieldOfView", "Camera" -> "Camera".
std::string to_pascal_case(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool cap_next = true;
    for (char ch : raw) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c)) {
            if (cap_next) {
                out.push_back(static_cast<char>(std::toupper(c)));
                cap_next = false;
            } else {
                out.push_back(ch);
            }
        } else {
            cap_next = true;
        }
    }
    if (out.empty()) return {};
    if (std::isdigit(static_cast<unsigned char>(out[0]))) return {};
    if (is_lua_keyword(out)) return {};
    return out;
}

struct ChainSegment {
    std::string name;
    bool is_instance_method = false;
};

struct ExprChain {
    std::vector<ChainSegment> segments;
    bool is_require = false;
    std::string resolved_root_path; // non-empty when root variable mapped to an instance path
};

bool is_instance_lookup_method(std::string_view m) {
    return m == "GetService" ||
           m == "WaitForChild" ||
           m == "FindFirstChild" ||
           m == "FindFirstChildOfClass" ||
           m == "FindFirstChildWhichIsA" ||
           m == "FindFirstAncestor" ||
           m == "FindFirstAncestorOfClass" ||
           m == "FindFirstAncestorWhichIsA";
}

bool extract_chain_impl(
    const ExprPtr& e,
    const std::unordered_map<std::string, std::string>& var_to_path,
    ExprChain& out) {
    if (!e) return false;

    if (const auto* nm = std::get_if<ExprName>(&e->data)) {
        auto it = var_to_path.find(nm->name);
        if (it != var_to_path.end()) {
            out.resolved_root_path = it->second;
            // Seed segments from the bound path so prefix lookups work seamlessly.
            size_t start = 0;
            while (start < it->second.size()) {
                size_t dot = it->second.find('.', start);
                std::string part = (dot == std::string::npos)
                    ? it->second.substr(start)
                    : it->second.substr(start, dot - start);
                if (!part.empty()) out.segments.push_back({part, false});
                if (dot == std::string::npos) break;
                start = dot + 1;
            }
            return !out.segments.empty();
        }
        out.segments.push_back({nm->name, false});
        return true;
    }

    if (const auto* ix = std::get_if<ExprIndex>(&e->data)) {
        const auto* key_str = ix->key ? std::get_if<ExprStr>(&ix->key->data) : nullptr;
        if (!key_str || key_str->bytes.empty()) return false;
        if (!extract_chain_impl(ix->table, var_to_path, out)) return false;
        out.segments.push_back({key_str->bytes, false});
        return true;
    }

    if (const auto* m = std::get_if<ExprMethod>(&e->data)) {
        if (!is_instance_lookup_method(m->method)) return false;
        if (m->args.empty()) return false;
        const auto* arg0 = std::get_if<ExprStr>(&m->args[0]->data);
        if (!arg0 || arg0->bytes.empty()) return false;
        if (!extract_chain_impl(m->obj, var_to_path, out)) return false;
        out.segments.push_back({arg0->bytes, true});
        return true;
    }

    if (const auto* c = std::get_if<ExprCall>(&e->data)) {
        const auto* fn = c->func ? std::get_if<ExprName>(&c->func->data) : nullptr;
        if (fn && fn->name == "require" && c->args.size() == 1) {
            out.is_require = true;
            return extract_chain_impl(c->args[0], var_to_path, out);
        }
        return false;
    }

    return false;
}

std::string join_path_lower(const std::vector<ChainSegment>& segs, size_t count) {
    std::string out;
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) out.push_back('.');
        out += to_lower(segs[i].name);
    }
    return out;
}

// Collects every identifier already present in the AST so generated names never collide.
void collect_all_idents_expr(const ExprPtr& e, std::set<std::string>& out) {
    if (!e) return;
    std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprName>) {
            out.insert(node.name);
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            collect_all_idents_expr(node.lhs, out);
            collect_all_idents_expr(node.rhs, out);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            collect_all_idents_expr(node.operand, out);
        } else if constexpr (std::is_same_v<T, ExprIndex>) {
            collect_all_idents_expr(node.table, out);
            collect_all_idents_expr(node.key, out);
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            collect_all_idents_expr(node.func, out);
            for (const auto& a : node.args) collect_all_idents_expr(a, out);
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            collect_all_idents_expr(node.obj, out);
            for (const auto& a : node.args) collect_all_idents_expr(a, out);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (const auto& f : node.fields) {
                collect_all_idents_expr(f.key, out);
                collect_all_idents_expr(f.value, out);
            }
        } else if constexpr (std::is_same_v<T, ExprFunc>) {
            if (node.body) {
                for (const auto& p : node.body->params) out.insert(p);
                for (const auto& s : node.body->body) {
                    // Forward call via lambda below
                    (void)s;
                }
            }
        }
    }, e->data);
}

void collect_all_idents_block(const Block& blk, std::set<std::string>& out);

void collect_all_idents_expr_deep(const ExprPtr& e, std::set<std::string>& out) {
    if (!e) return;
    if (const auto* f = std::get_if<ExprFunc>(&e->data)) {
        if (f->body) {
            for (const auto& p : f->body->params) out.insert(p);
            collect_all_idents_block(f->body->body, out);
        }
        return;
    }
    std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprName>) {
            out.insert(node.name);
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            collect_all_idents_expr_deep(node.lhs, out);
            collect_all_idents_expr_deep(node.rhs, out);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            collect_all_idents_expr_deep(node.operand, out);
        } else if constexpr (std::is_same_v<T, ExprIndex>) {
            collect_all_idents_expr_deep(node.table, out);
            collect_all_idents_expr_deep(node.key, out);
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            collect_all_idents_expr_deep(node.func, out);
            for (const auto& a : node.args) collect_all_idents_expr_deep(a, out);
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            collect_all_idents_expr_deep(node.obj, out);
            for (const auto& a : node.args) collect_all_idents_expr_deep(a, out);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (const auto& fld : node.fields) {
                collect_all_idents_expr_deep(fld.key, out);
                collect_all_idents_expr_deep(fld.value, out);
            }
        }
    }, e->data);
}

void collect_all_idents_block(const Block& blk, std::set<std::string>& out) {
    for (const auto& s : blk) {
        std::visit([&](const auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, StatAssign>) {
                for (const auto& e : node.lhs) collect_all_idents_expr_deep(e, out);
                for (const auto& e : node.rhs) collect_all_idents_expr_deep(e, out);
            } else if constexpr (std::is_same_v<T, StatLocal>) {
                for (const auto& n : node.names) out.insert(n);
                for (const auto& e : node.values) collect_all_idents_expr_deep(e, out);
            } else if constexpr (std::is_same_v<T, StatDo>) {
                collect_all_idents_block(node.body, out);
            } else if constexpr (std::is_same_v<T, StatWhile>) {
                collect_all_idents_expr_deep(node.cond, out);
                collect_all_idents_block(node.body, out);
            } else if constexpr (std::is_same_v<T, StatRepeat>) {
                collect_all_idents_block(node.body, out);
                collect_all_idents_expr_deep(node.cond, out);
            } else if constexpr (std::is_same_v<T, StatIf>) {
                for (const auto& [c, b] : node.branches) {
                    collect_all_idents_expr_deep(c, out);
                    collect_all_idents_block(b, out);
                }
                if (node.else_body) collect_all_idents_block(*node.else_body, out);
            } else if constexpr (std::is_same_v<T, StatNumFor>) {
                out.insert(node.var);
                collect_all_idents_expr_deep(node.from, out);
                collect_all_idents_expr_deep(node.to, out);
                if (node.step) collect_all_idents_expr_deep(node.step, out);
                collect_all_idents_block(node.body, out);
            } else if constexpr (std::is_same_v<T, StatGenFor>) {
                for (const auto& v : node.vars) out.insert(v);
                for (const auto& e : node.iters) collect_all_idents_expr_deep(e, out);
                collect_all_idents_block(node.body, out);
            } else if constexpr (std::is_same_v<T, StatReturn>) {
                for (const auto& e : node.values) collect_all_idents_expr_deep(e, out);
            } else if constexpr (std::is_same_v<T, StatCall>) {
                collect_all_idents_expr_deep(node.expr, out);
            }
        }, s.data);
    }
}

struct InstanceInfo {
    std::string base_name; // PascalCase base (e.g., "Part")
    size_t number = 1;     // Deterministic instance ID (e.g., 1)
    std::string ident() const { return base_name + std::to_string(number); }
};

struct NamingState {
    NamingOptions opts;
    std::set<std::string> used_names;
    std::unordered_map<std::string, size_t> base_counters;
    std::unordered_map<std::string, InstanceInfo> path_to_instance;
    size_t anon_func_counter = 1;

    std::string make_unique(std::string candidate) {
        if (!is_valid_luau_ident(candidate)) return {};
        if (!used_names.count(candidate)) {
            used_names.insert(candidate);
            return candidate;
        }
        size_t suffix = 2;
        while (used_names.count(candidate + "_" + std::to_string(suffix))) {
            ++suffix;
        }
        std::string res = candidate + "_" + std::to_string(suffix);
        used_names.insert(res);
        return res;
    }

    // Returns the deterministic InstanceInfo for a normalized instance path + PascalCase base name.
    // Reuses the existing number if the exact path was seen before; otherwise allocates the next number.
    InstanceInfo get_or_create_instance(const std::string& path_key, const std::string& pascal_base) {
        auto it = path_to_instance.find(path_key);
        if (it != path_to_instance.end()) {
            return it->second;
        }
        size_t& counter = base_counters[pascal_base];
        // Pick the lowest unused number >= counter+1 to avoid collisions with existing names.
        size_t num = counter + 1;
        while (used_names.count(pascal_base + std::to_string(num))) {
            ++num;
        }
        counter = num;
        InstanceInfo info{pascal_base, num};
        used_names.insert(info.ident());
        path_to_instance[path_key] = info;
        return info;
    }

    std::string next_anon_func_name() {
        for (;;) {
            std::string cand = "function_" + std::to_string(anon_func_counter++);
            if (!used_names.count(cand)) {
                used_names.insert(cand);
                return cand;
            }
        }
    }
};

// Returns a function expression even when the AST wraps it in parentheses.
const ExprFunc* get_function_expr(const ExprPtr& expr) {
    if (!expr) return nullptr;
    if (const auto* fn = std::get_if<ExprFunc>(&expr->data)) return fn;
    if (const auto* paren = std::get_if<ExprParen>(&expr->data)) {
        return get_function_expr(paren->inner);
    }
    return nullptr;
}

// Infers a deterministic name for `rhs` when assigned to a generic variable.
// Optionally populates `out_bound_path` if this variable itself represents an instance (not a property).
std::string infer_var_name(
    NamingState& st,
    const ExprPtr& rhs,
    const std::unordered_map<std::string, std::string>& var_to_path,
    std::string& out_bound_path) {
    out_bound_path.clear();
    if (!rhs) return {};

    // Function naming
    if (const auto* fn = get_function_expr(rhs)) {
        if (!st.opts.rename_functions) return {};
        if (fn->body && !fn->body->debug_name.empty() &&
            is_valid_luau_ident(fn->body->debug_name) &&
            !is_generic_var_name(fn->body->debug_name)) {
            return st.make_unique(fn->body->debug_name);
        }
        return st.next_anon_func_name();
    }

    if (!st.opts.rename_variables) return {};

    // Table constructors: e.g. {} -> info1, info2, ...
    if (std::holds_alternative<ExprTable>(rhs->data)) {
        const std::string base = "info";
        size_t& counter = st.base_counters[base];
        size_t num = counter + 1;
        while (st.used_names.count(base + std::to_string(num))) {
            ++num;
        }
        counter = num;
        std::string ident = base + std::to_string(num);
        st.used_names.insert(ident);
        return ident;
    }

    // Non-lookup method calls: e.g. workspace:GetServerTimeNow() -> GetServerTimeNow1
    if (const auto* m = std::get_if<ExprMethod>(&rhs->data);
        m && !is_instance_lookup_method(m->method)) {
        std::string method_base = to_pascal_case(m->method);
        if (method_base.empty()) return {};
        size_t& counter = st.base_counters[method_base];
        size_t num = counter + 1;
        while (st.used_names.count(method_base + std::to_string(num))) {
            ++num;
        }
        counter = num;
        std::string ident = method_base + std::to_string(num);
        st.used_names.insert(ident);
        return ident;
    }

    ExprChain chain;
    if (!extract_chain_impl(rhs, var_to_path, chain)) return {};
    if (chain.segments.size() < 2) return {};

    // require(workspace.ModuleScript) -> ModuleScript1
    if (chain.is_require) {
        std::string last_base = to_pascal_case(chain.segments.back().name);
        if (last_base.empty()) return {};
        std::string path_key = join_path_lower(chain.segments, chain.segments.size());
        auto info = st.get_or_create_instance(path_key, last_base);
        out_bound_path = path_key;
        return info.ident();
    }

    const size_t n = chain.segments.size();
    const auto& last = chain.segments.back();

    // Direct 2-segment reference (e.g., workspace.Part, game:GetService("Players"), parent:WaitForChild("Chess")),
    // chained instance lookup method (e.g., game:GetService("X"):WaitForChild("Y")),
    // or 3-segment game.<Service>.<Child> instance reference.
    bool is_game_service_child = (n == 3 && to_lower(chain.segments[0].name) == "game");
    if (n == 2 || last.is_instance_method || is_game_service_child) {
        std::string inst_base = to_pascal_case(last.name);
        if (inst_base.empty()) return {};
        std::string path_key = join_path_lower(chain.segments, n);
        auto info = st.get_or_create_instance(path_key, inst_base);
        out_bound_path = path_key;
        return info.ident();
    }

    // 3+ segment property chain (e.g., workspace.Part.Size -> Part1Size,
    // workspace.Camera.FieldOfView -> Camera1FieldOfView,
    // workspace.Folder.Model.Part.Position -> Part1Position).
    std::string inst_path = join_path_lower(chain.segments, n - 1);
    std::string inst_base = to_pascal_case(chain.segments[n - 2].name);
    std::string prop_suffix = to_pascal_case(last.name);
    if (inst_base.empty() || prop_suffix.empty()) return {};

    auto info = st.get_or_create_instance(inst_path, inst_base);
    std::string candidate = info.ident() + prop_suffix;
    return st.make_unique(candidate);
}


void collect_declared_locals_block(const Block& blk, std::set<std::string>& out) {
    for (const auto& s : blk) {
        std::visit([&](const auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, StatLocal>) {
                for (const auto& n : node.names) out.insert(n);
            } else if constexpr (std::is_same_v<T, StatDo>) {
                collect_declared_locals_block(node.body, out);
            } else if constexpr (std::is_same_v<T, StatWhile>) {
                collect_declared_locals_block(node.body, out);
            } else if constexpr (std::is_same_v<T, StatRepeat>) {
                collect_declared_locals_block(node.body, out);
            } else if constexpr (std::is_same_v<T, StatIf>) {
                for (const auto& [c, b] : node.branches) {
                    (void)c;
                    collect_declared_locals_block(b, out);
                }
                if (node.else_body) collect_declared_locals_block(*node.else_body, out);
            } else if constexpr (std::is_same_v<T, StatNumFor>) {
                out.insert(node.var);
                collect_declared_locals_block(node.body, out);
            } else if constexpr (std::is_same_v<T, StatGenFor>) {
                for (const auto& v : node.vars) out.insert(v);
                collect_declared_locals_block(node.body, out);
            }
        }, s.data);
    }
}

std::unordered_map<std::string, std::string> filter_shadowed(
    const std::unordered_map<std::string, std::string>& map,
    const std::shared_ptr<FuncBody>& fn_body) {
    if (map.empty() || !fn_body) return {};
    std::set<std::string> shadowed(fn_body->params.begin(), fn_body->params.end());
    collect_declared_locals_block(fn_body->body, shadowed);
    std::unordered_map<std::string, std::string> out;
    for (const auto& [k, v] : map) {
        if (!shadowed.count(k)) out[k] = v;
    }
    return out;
}

void apply_rename_expr(ExprPtr& e, const std::unordered_map<std::string, std::string>& renames);

void apply_rename_block(Block& blk, const std::unordered_map<std::string, std::string>& renames) {
    if (renames.empty()) return;
    for (auto& s : blk) {
        std::visit([&](auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, StatAssign>) {
                for (auto& e : node.lhs) apply_rename_expr(e, renames);
                for (auto& e : node.rhs) apply_rename_expr(e, renames);
            } else if constexpr (std::is_same_v<T, StatLocal>) {
                for (auto& e : node.values) apply_rename_expr(e, renames);
            } else if constexpr (std::is_same_v<T, StatDo>) {
                apply_rename_block(node.body, renames);
            } else if constexpr (std::is_same_v<T, StatWhile>) {
                apply_rename_expr(node.cond, renames);
                apply_rename_block(node.body, renames);
            } else if constexpr (std::is_same_v<T, StatRepeat>) {
                apply_rename_block(node.body, renames);
                apply_rename_expr(node.cond, renames);
            } else if constexpr (std::is_same_v<T, StatIf>) {
                for (auto& [c, b] : node.branches) {
                    apply_rename_expr(c, renames);
                    apply_rename_block(b, renames);
                }
                if (node.else_body) apply_rename_block(*node.else_body, renames);
            } else if constexpr (std::is_same_v<T, StatNumFor>) {
                apply_rename_expr(node.from, renames);
                apply_rename_expr(node.to, renames);
                if (node.step) apply_rename_expr(node.step, renames);
                apply_rename_block(node.body, renames);
            } else if constexpr (std::is_same_v<T, StatGenFor>) {
                for (auto& e : node.iters) apply_rename_expr(e, renames);
                apply_rename_block(node.body, renames);
            } else if constexpr (std::is_same_v<T, StatReturn>) {
                for (auto& e : node.values) apply_rename_expr(e, renames);
            } else if constexpr (std::is_same_v<T, StatCall>) {
                apply_rename_expr(node.expr, renames);
            }
        }, s.data);
    }
}

void apply_rename_expr(ExprPtr& e, const std::unordered_map<std::string, std::string>& renames) {
    if (!e || renames.empty()) return;
    std::visit([&](auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprName>) {
            auto it = renames.find(node.name);
            if (it != renames.end()) {
                node.name = it->second;
            }
        } else if constexpr (std::is_same_v<T, ExprBinOp>) {
            apply_rename_expr(node.lhs, renames);
            apply_rename_expr(node.rhs, renames);
        } else if constexpr (std::is_same_v<T, ExprUnOp>) {
            apply_rename_expr(node.operand, renames);
        } else if constexpr (std::is_same_v<T, ExprIndex>) {
            apply_rename_expr(node.table, renames);
            apply_rename_expr(node.key, renames);
        } else if constexpr (std::is_same_v<T, ExprCall>) {
            apply_rename_expr(node.func, renames);
            for (auto& a : node.args) apply_rename_expr(a, renames);
        } else if constexpr (std::is_same_v<T, ExprMethod>) {
            apply_rename_expr(node.obj, renames);
            for (auto& a : node.args) apply_rename_expr(a, renames);
        } else if constexpr (std::is_same_v<T, ExprTable>) {
            for (auto& f : node.fields) {
                apply_rename_expr(f.key, renames);
                apply_rename_expr(f.value, renames);
            }
        } else if constexpr (std::is_same_v<T, ExprFunc>) {
            if (!node.body) return;
            // Respect both parameter and local/loop-var shadowing inside nested functions.
            auto filtered = filter_shadowed(renames, node.body);
            if (!filtered.empty()) {
                apply_rename_block(node.body->body, filtered);
            }
        }
    }, e->data);
}

void name_block(
    Block& blk,
    NamingState& st,
    const std::unordered_map<std::string, std::string>& outer_renames,
    const std::unordered_map<std::string, std::string>& outer_var_paths) {
    std::unordered_map<std::string, std::string> active_renames = outer_renames;
    std::unordered_map<std::string, std::string> var_to_path = outer_var_paths;

    for (auto& s : blk) {
        if (auto* loc = std::get_if<StatLocal>(&s.data)) {
            // Apply active renames to non-function RHS expressions first.
            // Nested function bodies are renamed in their own lexical scope via name_block.
            for (auto& v : loc->values) {
                if (auto* fn = std::get_if<ExprFunc>(&v->data); fn && fn->body) {
                    auto inner_renames = filter_shadowed(active_renames, fn->body);
                    auto inner_paths = filter_shadowed(var_to_path, fn->body);
                    name_block(fn->body->body, st, inner_renames, inner_paths);
                } else {
                    apply_rename_expr(v, active_renames);
                }
            }

            if (loc->names.size() == 1 && loc->values.size() == 1) {
                std::string& old_name = loc->names[0];
                bool renamed = false;
                if (is_generic_var_name(old_name)) {
                    std::string bound_path;
                    std::string new_name = infer_var_name(st, loc->values[0], var_to_path, bound_path);
                    if (!new_name.empty()) {
                        active_renames[old_name] = new_name;
                        if (!bound_path.empty()) {
                            var_to_path[new_name] = bound_path;
                        }
                        old_name = new_name;
                        renamed = true;
                    }
                }
                if (!renamed) {
                    // Fresh local declaration shadows any outer variable with the same name.
                    active_renames.erase(old_name);
                    var_to_path.erase(old_name);
                }
            } else {
                // Multi-name local declaration: do not let outer renames accidentally clobber freshly declared locals.
                for (const auto& n : loc->names) {
                    active_renames.erase(n);
                    var_to_path.erase(n);
                }
            }
            continue;
        }

        if (auto* as = std::get_if<StatAssign>(&s.data)) {
            // Decompiled global/named function declarations can arrive as
            // `vN = function(...)` assignments rather than StatLocal nodes.
            // Give those functions the same stable function_N names.
            if (as->lhs.size() == 1 && as->rhs.size() == 1) {
                auto* lhs_name = as->lhs[0]
                    ? std::get_if<ExprName>(&as->lhs[0]->data)
                    : nullptr;
                if (lhs_name && is_generic_var_name(lhs_name->name) &&
                    get_function_expr(as->rhs[0]) && st.opts.rename_functions) {
                    const std::string old_name = lhs_name->name;
                    std::string ignored_bound_path;
                    std::string new_name = infer_var_name(
                        st, as->rhs[0], var_to_path, ignored_bound_path);
                    if (!new_name.empty()) {
                        active_renames[old_name] = new_name;
                        var_to_path.erase(old_name);
                    }
                }
            }

            for (auto& e : as->lhs) apply_rename_expr(e, active_renames);
            for (auto& e : as->rhs) {
                if (const auto* fn = get_function_expr(e); fn && fn->body) {
                    auto inner_renames = filter_shadowed(active_renames, fn->body);
                    auto inner_paths = filter_shadowed(var_to_path, fn->body);
                    name_block(fn->body->body, st, inner_renames, inner_paths);
                } else {
                    apply_rename_expr(e, active_renames);
                }
            }
            continue;
        }

        if (auto* iff = std::get_if<StatIf>(&s.data)) {
            for (auto& [c, b] : iff->branches) {
                apply_rename_expr(c, active_renames);
                name_block(b, st, active_renames, var_to_path);
            }
            if (iff->else_body) {
                name_block(*iff->else_body, st, active_renames, var_to_path);
            }
            continue;
        }

        if (auto* wl = std::get_if<StatWhile>(&s.data)) {
            apply_rename_expr(wl->cond, active_renames);
            name_block(wl->body, st, active_renames, var_to_path);
            continue;
        }

        if (auto* rl = std::get_if<StatRepeat>(&s.data)) {
            name_block(rl->body, st, active_renames, var_to_path);
            apply_rename_expr(rl->cond, active_renames);
            continue;
        }

        if (auto* dob = std::get_if<StatDo>(&s.data)) {
            name_block(dob->body, st, active_renames, var_to_path);
            continue;
        }

        if (auto* nf = std::get_if<StatNumFor>(&s.data)) {
            apply_rename_expr(nf->from, active_renames);
            apply_rename_expr(nf->to, active_renames);
            if (nf->step) apply_rename_expr(nf->step, active_renames);
            auto inner_renames = active_renames;
            auto inner_paths = var_to_path;
            inner_renames.erase(nf->var);
            inner_paths.erase(nf->var);
            name_block(nf->body, st, inner_renames, inner_paths);
            continue;
        }

        if (auto* gf = std::get_if<StatGenFor>(&s.data)) {
            for (auto& e : gf->iters) apply_rename_expr(e, active_renames);
            auto inner_renames = active_renames;
            auto inner_paths = var_to_path;
            for (const auto& v : gf->vars) {
                inner_renames.erase(v);
                inner_paths.erase(v);
            }
            name_block(gf->body, st, inner_renames, inner_paths);
            continue;
        }

        if (auto* rt = std::get_if<StatReturn>(&s.data)) {
            for (auto& e : rt->values) apply_rename_expr(e, active_renames);
            continue;
        }

        if (auto* cl = std::get_if<StatCall>(&s.data)) {
            apply_rename_expr(cl->expr, active_renames);
            continue;
        }
    }
}

} // namespace

void apply_semantic_naming(Block& root, const NamingOptions& opts) {
    if (!opts.rename_variables && !opts.rename_functions) return;
    NamingState st;
    st.opts = opts;
    collect_all_idents_block(root, st.used_names);
    st.used_names.insert("__pc");
    name_block(root, st, {}, {});
}

} // namespace luau_dec
