#pragma once

#include "luau_dec/proto.hpp"

#include <cstdint>
#include <ostream>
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

// Run the selected mode on a parsed Proto and return the text result.
std::string run_engine(const Proto& proto, Mode mode);

// Non-throwing: parse raw bytecode and run the selected mode.
EngineResult process_bytecode(std::span<const uint8_t> data, Mode mode);

// Stream output directly to any std::ostream (e.g., std::cout, std::ostringstream, std::ofstream).
bool stream_bytecode(std::span<const uint8_t> data, Mode mode, std::ostream& out, std::string& out_error);

// Direct string-returning API (throws std::runtime_error on parse/IO error).
std::string decompiled_result(std::span<const uint8_t> data);
std::string decompiled_result(const std::string& input_path);
std::string disassembled_result(std::span<const uint8_t> data);
std::string disassembled_result(const std::string& input_path);

} // namespace luau_dec
