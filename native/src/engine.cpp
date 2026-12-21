#include "luau_dec/engine.hpp"
#include "luau_dec/decompiler.hpp"
#include "luau_dec/disasm.hpp"
#include "luau_dec/parser.hpp"

#include <fstream>
#include <stdexcept>
#include <vector>

namespace luau_dec {

namespace {

std::vector<uint8_t> read_file_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        throw std::runtime_error("Error opening input file: " + path);
    }
    auto size = in.tellg();
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (size > 0 && !in.read(reinterpret_cast<char*>(data.data()), size)) {
        throw std::runtime_error("Error reading input file: " + path);
    }
    return data;
}

} // namespace

bool parse_bytecode(std::span<const uint8_t> data, Proto& out_proto, std::string& out_error) {
    ParseResult parsed = parse_luau_bytecode(data);
    if (!parsed.ok) {
        out_error = parsed.error;
        return false;
    }
    if (luau_opcodes_encoded(parsed.main_proto)) {
        decode_luau_opcodes(parsed.main_proto);
    }
    out_proto = std::move(parsed.main_proto);
    return true;
}

std::string run_engine(const Proto& proto, Mode mode) {
    switch (mode) {
        case Mode::Disassemble:
            return disassemble_luau_str(proto, "0", true);
        case Mode::Cfg:
            return flow_dot(proto);
        case Mode::Decompile:
            return decompile(proto);
    }
    return {};
}

EngineResult process_bytecode(std::span<const uint8_t> data, Mode mode) {
    EngineResult res;
    Proto proto;
    if (!parse_bytecode(data, proto, res.error)) {
        return res;
    }
    res.output = run_engine(proto, mode);
    res.ok = true;
    return res;
}

bool stream_bytecode(std::span<const uint8_t> data, Mode mode, std::ostream& out, std::string& out_error) {
    Proto proto;
    if (!parse_bytecode(data, proto, out_error)) {
        return false;
    }
    switch (mode) {
        case Mode::Disassemble:
            disassemble_luau(proto, "0", out, true);
            break;
        case Mode::Cfg: {
            std::string dot = flow_dot(proto);
            out.write(dot.data(), static_cast<std::streamsize>(dot.size()));
            break;
        }
        case Mode::Decompile: {
            std::string src = decompile(proto);
            out.write(src.data(), static_cast<std::streamsize>(src.size()));
            break;
        }
    }
    return out.good();
}

std::string decompiled_result(std::span<const uint8_t> data) {
    auto res = process_bytecode(data, Mode::Decompile);
    if (!res.ok) {
        throw std::runtime_error(res.error);
    }
    return std::move(res.output);
}

std::string decompiled_result(const std::string& input_path) {
    auto bytes = read_file_bytes(input_path);
    return decompiled_result(bytes);
}

std::string disassembled_result(std::span<const uint8_t> data) {
    auto res = process_bytecode(data, Mode::Disassemble);
    if (!res.ok) {
        throw std::runtime_error(res.error);
    }
    return std::move(res.output);
}

std::string disassembled_result(const std::string& input_path) {
    auto bytes = read_file_bytes(input_path);
    return disassembled_result(bytes);
}

} // namespace luau_dec
