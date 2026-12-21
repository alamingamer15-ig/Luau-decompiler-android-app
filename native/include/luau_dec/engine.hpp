#pragma once

#include "luau_dec/proto.hpp"

#include <cstdint>
#include <span>
#include <string>

namespace luau_dec {

enum class Mode {
    Disassemble,
    Decompile,
    Cfg,
};

struct EngineResult {
    bool ok = false;
    std::string output;
    std::string error;
};

// Parse raw Luau bytecode (auto-decodes Roblox x227 scrambled opcodes).
bool parse_bytecode(std::span<const uint8_t> data, Proto& out_proto, std::string& out_error);

// Run the selected mode on a parsed Proto.
std::string run_engine(const Proto& proto, Mode mode);

// Convenience: parse raw bytecode and run the selected mode.
EngineResult process_bytecode(std::span<const uint8_t> data, Mode mode);

} // namespace luau_dec
