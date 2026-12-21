#include "luau_dec/engine.hpp"
#include "luau_dec/decompiler.hpp"
#include "luau_dec/disasm.hpp"
#include "luau_dec/parser.hpp"

namespace luau_dec {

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

} // namespace luau_dec
