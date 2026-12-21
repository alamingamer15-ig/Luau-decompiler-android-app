#pragma once

#include "luau_dec/ast.hpp"

#include <string>

namespace luau_dec {

bool is_lua_ident(const std::string& s);
bool is_lua_keyword(const std::string& s);
bool is_valid_lvalue(const Expr& e);
std::string lua_string_literal(const std::string& bytes);
std::string expr_str(const Expr& e);
std::string print_block(const Block& block, size_t indent = 0);

} // namespace luau_dec
