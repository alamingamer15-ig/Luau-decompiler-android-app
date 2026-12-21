#pragma once

#include "luau_dec/proto.hpp"

#include <optional>
#include <ostream>
#include <string>

namespace luau_dec {

// Return the human-readable mnemonic for a Luau opcode (0..94).
const char* luau_op_name(uint32_t op);

// Disassemble `f` (and recursively its sub-prototypes) to `out`.
void disassemble_luau(const Proto& f, const std::string& name, std::ostream& out, bool recursive = true);

// Disassemble `f` to a string.
std::string disassemble_luau_str(const Proto& f, const std::string& name = "0", bool recursive = true);

} // namespace luau_dec
