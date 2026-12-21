#pragma once

#include "luau_dec/ast.hpp"
#include "luau_dec/proto.hpp"

#include <string>

namespace luau_dec {

struct DecompileOptions {
    bool reuse_locals = true;
};

// Export the top-level function's control-flow graph as Graphviz DOT.
std::string flow_dot(const Proto& proto);

// Decompile a Luau Proto to an AST Block.
Block decompile_to_block(const Proto& proto, const DecompileOptions& opts = {});

// Decompile a Luau Proto to Luau source code.
std::string decompile(const Proto& proto, const DecompileOptions& opts = {});

} // namespace luau_dec
