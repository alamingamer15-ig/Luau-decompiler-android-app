#pragma once

#include "luau_dec/proto.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <variant>

namespace luau_dec {

struct ParseResult {
    bool ok = false;
    Proto main_proto;
    std::string error;
};

// Luau opcodes that take a trailing AUX word (from Luau/BytecodeUtils.h / disassembler/src/luau.rs).
bool luau_has_aux(uint32_t op);

// Length in 32-bit words of a Luau instruction (1, or 2 if followed by AUX).
size_t luau_op_length(uint32_t op);

// Parse raw Luau bytecode (versions 3..14).
ParseResult parse_luau_bytecode(std::span<const uint8_t> data);

// Check whether opcodes appear scrambled by Roblox's x227 encoding (PREPVARARGS 65 -> 163).
bool luau_opcodes_encoded(const Proto& main_proto);

// Undo Roblox opcode scrambling in-place (multiply opcode byte by 203 mod 256).
void decode_luau_opcodes(Proto& proto);

} // namespace luau_dec
