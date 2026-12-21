#pragma once

#include "luau_dec/ast.hpp"

#include <string>

namespace luau_dec {

struct NamingOptions {
    bool rename_variables = true;
    bool rename_functions = true;
};

// Deterministically infers semantic variable names ([InstanceName][Number][PropertyName?])
// and function names (preserving debug names, else function_[Number]) from the AST.
// Modifies declarations and all matching in-scope references consistently.
void apply_semantic_naming(Block& root, const NamingOptions& opts = {});

} // namespace luau_dec
