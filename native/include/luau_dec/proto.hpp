#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace luau_dec {

struct NilValue {};

struct TableConstant {
    // Keys are indices into the proto's constant table (Luau DUPTABLE template).
    std::vector<uint32_t> keys;
    // Optional parallel value constant indices (tag 8 LBC_CONSTANT_TABLE_WITH_CONSTANTS; -1 = nil/dynamic).
    std::vector<int32_t> values;
};

struct VectorConstant {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

struct ClosureConstant {
    size_t proto_idx = 0;
};

struct ImportConstant {
    uint32_t iid = 0;
};

using LuaConstantValue = std::variant<
    NilValue,
    bool,
    double,
    int64_t,
    std::string,
    ImportConstant,
    TableConstant,
    ClosureConstant,
    VectorConstant
>;

struct LuaConstant {
    LuaConstantValue value = NilValue{};

    bool is_nil() const { return std::holds_alternative<NilValue>(value); }
    bool is_bool() const { return std::holds_alternative<bool>(value); }
    bool is_double() const { return std::holds_alternative<double>(value); }
    bool is_int() const { return std::holds_alternative<int64_t>(value); }
    bool is_string() const { return std::holds_alternative<std::string>(value); }
    bool is_closure() const { return std::holds_alternative<ClosureConstant>(value); }
    bool is_table() const { return std::holds_alternative<TableConstant>(value); }
    bool is_vector() const { return std::holds_alternative<VectorConstant>(value); }
    bool is_import() const { return std::holds_alternative<ImportConstant>(value); }

    std::string to_string() const;
};

struct UpvalDesc {
    bool on_stack = false;
    uint8_t idx = 0;
};

struct LocVar {
    std::string name;
    size_t start_pc = 0;
    size_t end_pc = 0;
    std::optional<uint16_t> reg;
};

struct Proto {
    uint8_t version = 0x51;       // 0x51 for Luau (Lua 5.1-compatible semantics)
    uint8_t bytecode_version = 0; // Original Luau bytecode version (3..14)
    uint64_t linedefined = 0;
    uint8_t numparams = 0;
    uint8_t is_vararg = 0;
    uint8_t flags = 0;
    uint8_t maxstacksize = 0;
    size_t sizecode = 0;
    std::vector<uint32_t> code;
    size_t sizep = 0;
    std::vector<Proto> p;
    std::vector<LuaConstant> constants;
    std::vector<std::string> upvalue_names;
    std::vector<UpvalDesc> upvalue_infos;
    uint8_t num_upvalues = 0;
    std::vector<LocVar> locals;
    std::string debug_name;
    bool luau = true;
};

inline uint8_t nups(const Proto& f) {
    return f.upvalue_infos.empty() ? f.num_upvalues : static_cast<uint8_t>(f.upvalue_infos.size());
}

} // namespace luau_dec
