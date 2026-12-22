#include "luau_dec/parser.hpp"
#include "luau_dec/printer.hpp"

#include <cstring>
#include <iomanip>
#include <sstream>

namespace luau_dec {

std::string LuaConstant::to_string() const {
    if (std::holds_alternative<NilValue>(value)) return "nil";
    if (const auto* b = std::get_if<bool>(&value)) return *b ? "true" : "false";
    if (const auto* i = std::get_if<int64_t>(&value)) return std::to_string(*i);
    if (const auto* d = std::get_if<double>(&value)) {
        std::ostringstream oss;
        oss << std::setprecision(15) << *d;
        return oss.str();
    }
    if (const auto* s = std::get_if<std::string>(&value)) return lua_string_literal(*s);
    if (const auto* imp = std::get_if<ImportConstant>(&value)) {
        std::ostringstream oss;
        oss << "import(0x" << std::hex << imp->iid << ")";
        return oss.str();
    }
    if (std::holds_alternative<TableConstant>(value)) return "table_template";
    if (const auto* cl = std::get_if<ClosureConstant>(&value)) {
        return "proto(" + std::to_string(cl->proto_idx) + ")";
    }
    if (const auto* v = std::get_if<VectorConstant>(&value)) {
        std::ostringstream oss;
        oss << "vector(" << v->x << ", " << v->y << ", " << v->z << ", " << v->w << ")";
        return oss.str();
    }
    return "nil";
}

bool luau_has_aux(uint32_t op) {
    switch (op) {
        case 7:  // GETGLOBAL
        case 8:  // SETGLOBAL
        case 12: // GETIMPORT
        case 15: // GETTABLEKS
        case 16: // SETTABLEKS
        case 20: // NAMECALL
        case 27: case 28: case 29: case 30: case 31: case 32: // JUMPIFEQ..JUMPIFNOTLT
        case 53: // NEWTABLE
        case 55: // SETLIST
        case 58: // FORGLOOP
        case 60: // FASTCALL3
        case 66: // LOADKX
        case 74: // FASTCALL2
        case 75: // FASTCALL2K
        case 77: case 78: case 79: case 80: // JUMPXEQK*
        case 83: case 84: case 85: case 86: case 87: case 88: // GETUDATAKS..CMPPROTO
        case 90: case 91: case 93: case 94:
            return true;
        default:
            return false;
    }
}

size_t luau_op_length(uint32_t op) {
    return luau_has_aux(op) ? 2 : 1;
}

bool luau_opcodes_encoded(const Proto& main_proto) {
    // PREPVARARGS (65) * 227 mod 256 == 163
    return !main_proto.code.empty() && ((main_proto.code[0] & 0xFFu) == 163u);
}

void decode_luau_opcodes(Proto& proto) {
    size_t pc = 0;
    while (pc < proto.code.size()) {
        uint32_t op = ((proto.code[pc] & 0xFFu) * 203u) & 0xFFu;
        proto.code[pc] = (proto.code[pc] & ~0xFFu) | op;
        pc += luau_op_length(op);
    }
    for (auto& sub : proto.p) {
        decode_luau_opcodes(sub);
    }
}

namespace {

// Luau serialized bytecode constant tags (Common/include/Luau/Bytecode.h)
constexpr uint8_t LBC_CONSTANT_NIL = 0;
constexpr uint8_t LBC_CONSTANT_BOOLEAN = 1;
constexpr uint8_t LBC_CONSTANT_NUMBER = 2;
constexpr uint8_t LBC_CONSTANT_STRING = 3;
constexpr uint8_t LBC_CONSTANT_IMPORT = 4;
constexpr uint8_t LBC_CONSTANT_TABLE = 5;
constexpr uint8_t LBC_CONSTANT_CLOSURE = 6;
constexpr uint8_t LBC_CONSTANT_VECTOR = 7;
constexpr uint8_t LBC_CONSTANT_TABLE_WITH_CONSTANTS = 8;

constexpr uint8_t LBC_VERSION_MIN = 3;
constexpr uint8_t LBC_VERSION_MAX = 14;
constexpr uint8_t LBC_TYPE_VERSION_MIN = 4;

class Reader {
public:
    explicit Reader(std::span<const uint8_t> data) : data_(data) {}

    bool ok() const { return ok_; }
    size_t pos() const { return pos_; }
    size_t remaining() const { return data_.size() - pos_; }
    void seek(size_t p) { if (p <= data_.size()) pos_ = p; else fail("Seek out of bounds"); }
    const std::string& error() const { return err_; }

    uint8_t read_u8() {
        if (pos_ >= data_.size()) {
            fail("Unexpected end of Luau bytecode");
            return 0;
        }
        return data_[pos_++];
    }

    uint32_t read_u32() {
        if (remaining() < 4) {
            fail("Unexpected end of Luau bytecode reading u32");
            return 0;
        }
        uint32_t v = 0;
        std::memcpy(&v, data_.data() + pos_, 4);
        pos_ += 4;
        return v;
    }

    double read_f64() {
        if (remaining() < 8) {
            fail("Unexpected end of Luau bytecode reading double");
            return 0.0;
        }
        double v = 0.0;
        std::memcpy(&v, data_.data() + pos_, 8);
        pos_ += 8;
        return v;
    }

    float read_f32() {
        if (remaining() < 4) {
            fail("Unexpected end of Luau bytecode reading float");
            return 0.0f;
        }
        float v = 0.0f;
        std::memcpy(&v, data_.data() + pos_, 4);
        pos_ += 4;
        return v;
    }

    uint32_t read_varint() {
        uint32_t result = 0;
        int shift = 0;
        for (;;) {
            if (shift >= 35) {
                fail("Malformed varint in Luau bytecode");
                return 0;
            }
            uint8_t b = read_u8();
            if (!ok_) return 0;
            if (shift == 28 && (b & 0xF0u) != 0) {
                fail("32-bit varint overflow in Luau bytecode");
                return 0;
            }
            result |= static_cast<uint32_t>(b & 0x7Fu) << shift;
            shift += 7;
            if ((b & 0x80u) == 0) break;
        }
        return result;
    }

    std::string read_bytes(size_t len) {
        if (len > remaining()) {
            fail("Unexpected end of Luau bytecode reading bytes");
            return {};
        }
        std::string s(reinterpret_cast<const char*>(data_.data() + pos_), len);
        pos_ += len;
        return s;
    }

    void skip(size_t len) {
        if (len > remaining()) {
            fail("Unexpected end of Luau bytecode skipping bytes");
            return;
        }
        pos_ += len;
    }

    std::string read_string_ref(const std::vector<std::string>& strings) {
        uint32_t id = read_varint();
        if (!ok_ || id == 0) return {};
        if (id > strings.size()) {
            fail("Invalid string table index in Luau bytecode");
            return {};
        }
        return strings[id - 1];
    }

    void fail(const std::string& msg) {
        if (ok_) {
            ok_ = false;
            err_ = msg;
        }
    }

private:
    std::span<const uint8_t> data_;
    size_t pos_ = 0;
    bool ok_ = true;
    std::string err_;
};

} // namespace

ParseResult parse_luau_bytecode(std::span<const uint8_t> data) {
    ParseResult res;
    if (data.empty()) {
        res.error = "Empty bytecode buffer";
        return res;
    }

    Reader r(data);
    uint8_t version = r.read_u8();
    if (version == 0) {
        // Version 0 indicates a compile error string payload in Luau.
        std::string msg(reinterpret_cast<const char*>(data.data() + 1), data.size() - 1);
        res.error = "Luau bytecode contains compile error: " + msg;
        return res;
    }
    if (version < LBC_VERSION_MIN || version > LBC_VERSION_MAX) {
        res.error = "Unsupported Luau bytecode version: " + std::to_string(version);
        return res;
    }

    uint8_t types_version = 0;
    if (version >= LBC_TYPE_VERSION_MIN) {
        types_version = r.read_u8();
        if (types_version > 3) {
            res.error = "Unsupported Luau types version: " + std::to_string(types_version);
            return res;
        }
    }

    // String table
    uint32_t string_count = r.read_varint();
    if (!r.ok()) { res.error = r.error(); return res; }
    if (string_count > r.remaining()) {
        res.error = "String table count exceeds remaining bytecode";
        return res;
    }
    std::vector<std::string> strings;
    strings.reserve(string_count);
    for (uint32_t i = 0; i < string_count && r.ok(); ++i) {
        uint32_t len = r.read_varint();
        strings.push_back(r.read_bytes(len));
    }

    // Optional userdata type mapping (types_version == 3)
    if (types_version == 3 && r.ok()) {
        for (;;) {
            uint8_t idx = r.read_u8();
            if (!r.ok() || idx == 0) break;
            (void)r.read_varint(); // string index
        }
    }

    // Prototypes
    uint32_t proto_count = r.read_varint();
    if (!r.ok()) { res.error = r.error(); return res; }
    if (proto_count == 0 || proto_count > r.remaining()) {
        res.error = "Invalid or unreasonable Luau prototype count";
        return res;
    }
    std::vector<Proto> protos(proto_count);

    // Track child proto indices for linking after all protos are parsed
    std::vector<std::vector<uint32_t>> child_indices(proto_count);

    for (uint32_t i = 0; i < proto_count && r.ok(); ++i) {
        Proto& p = protos[i];
        uint32_t proto_byte_size = (version >= 14) ? r.read_varint() : 0;
        size_t proto_body_start = r.pos();
        p.version = 0x51;
        p.bytecode_version = version;
        p.luau = true;

        p.maxstacksize = r.read_u8();
        p.numparams = r.read_u8();
        p.num_upvalues = r.read_u8();
        p.is_vararg = r.read_u8();

        if (version >= LBC_TYPE_VERSION_MIN) {
            p.flags = r.read_u8();
            uint32_t typesize = r.read_varint();
            if (typesize > r.remaining()) r.fail("Type information exceeds remaining bytecode");
            else if (typesize > 0) r.skip(typesize);
        }

        // Instructions
        uint32_t sizecode = r.read_varint();
        if (sizecode > r.remaining() / 4) {
            r.fail("Instruction count exceeds remaining bytecode");
            break;
        }
        p.sizecode = sizecode;
        p.code.resize(sizecode);
        for (uint32_t j = 0; j < sizecode && r.ok(); ++j) {
            p.code[j] = r.read_u32();
        }

        // Constants
        uint32_t sizek = r.read_varint();
        if (sizek > r.remaining()) {
            r.fail("Constant count exceeds remaining bytecode");
            break;
        }
        p.constants.resize(sizek);
        for (uint32_t j = 0; j < sizek && r.ok(); ++j) {
            uint8_t tag = r.read_u8();
            switch (tag) {
                case LBC_CONSTANT_NIL:
                    p.constants[j].value = NilValue{};
                    break;
                case LBC_CONSTANT_BOOLEAN:
                    p.constants[j].value = (r.read_u8() != 0);
                    break;
                case LBC_CONSTANT_NUMBER: {
                    double d = r.read_f64();
                    p.constants[j].value = d;
                    break;
                }
                case LBC_CONSTANT_STRING:
                    p.constants[j].value = r.read_string_ref(strings);
                    break;
                case LBC_CONSTANT_IMPORT:
                    p.constants[j].value = ImportConstant{r.read_u32()};
                    break;
                case LBC_CONSTANT_TABLE: {
                    uint32_t keys = r.read_varint();
                    if (keys > r.remaining()) {
                        r.fail("Table key count exceeds remaining bytecode");
                        break;
                    }
                    TableConstant tc;
                    tc.keys.reserve(keys);
                    for (uint32_t k = 0; k < keys && r.ok(); ++k) {
                        tc.keys.push_back(r.read_varint());
                    }
                    p.constants[j].value = std::move(tc);
                    break;
                }
                case LBC_CONSTANT_CLOSURE: {
                    uint32_t pid = r.read_varint();
                    p.constants[j].value = ClosureConstant{pid};
                    break;
                }
                case LBC_CONSTANT_VECTOR: {
                    VectorConstant vc;
                    vc.x = r.read_f32();
                    vc.y = r.read_f32();
                    vc.z = r.read_f32();
                    vc.w = r.read_f32();
                    p.constants[j].value = vc;
                    break;
                }
                case LBC_CONSTANT_TABLE_WITH_CONSTANTS: {
                    uint32_t keys = r.read_varint();
                    if (keys > r.remaining() / 5) {
                        r.fail("Table-with-constants key count exceeds remaining bytecode");
                        break;
                    }
                    TableConstant tc;
                    tc.keys.reserve(keys);
                    tc.values.reserve(keys);
                    for (uint32_t k = 0; k < keys && r.ok(); ++k) {
                        tc.keys.push_back(r.read_varint());
                        uint32_t raw_val = r.read_u32();
                        int32_t val_idx = 0;
                        std::memcpy(&val_idx, &raw_val, 4);
                        tc.values.push_back(val_idx);
                    }
                    p.constants[j].value = std::move(tc);
                    break;
                }
                default:
                    r.fail("Unknown Luau constant tag: " + std::to_string(tag));
                    break;
            }
        }

        // Child prototypes (indices into flat protos table)
        uint32_t sizep = r.read_varint();
        if (sizep > r.remaining()) {
            r.fail("Child prototype count exceeds remaining bytecode");
            break;
        }
        p.sizep = sizep;
        child_indices[i].reserve(sizep);
        for (uint32_t j = 0; j < sizep && r.ok(); ++j) {
            child_indices[i].push_back(r.read_varint());
        }

        // Line defined & debug name
        p.linedefined = r.read_varint();
        p.debug_name = r.read_string_ref(strings);

        // Optional lineinfo
        uint8_t has_lineinfo = r.read_u8();
        if (has_lineinfo && r.ok()) {
            uint8_t linegaplog2 = r.read_u8();
            if (linegaplog2 > 31) {
                r.fail("Invalid Luau line info gap");
                break;
            }
            uint32_t intervals = (sizecode == 0) ? 0 : (((sizecode - 1) >> linegaplog2) + 1);
            r.skip(sizecode);               // lineinfo deltas
            r.skip(size_t(intervals) * 4);  // abslineinfo
        }

        // Optional debuginfo (locals + upvalue names)
        uint8_t has_debuginfo = r.read_u8();
        if (has_debuginfo && r.ok()) {
            uint32_t sizelocvars = r.read_varint();
            if (sizelocvars > r.remaining() / 4) {
                r.fail("Local variable count exceeds remaining bytecode");
                break;
            }
            p.locals.reserve(sizelocvars);
            for (uint32_t j = 0; j < sizelocvars && r.ok(); ++j) {
                LocVar lv;
                lv.name = r.read_string_ref(strings);
                lv.start_pc = r.read_varint();
                lv.end_pc = r.read_varint();
                lv.reg = static_cast<uint16_t>(r.read_u8());
                p.locals.push_back(std::move(lv));
            }
            uint32_t sizeupvals = r.read_varint();
            if (sizeupvals > r.remaining()) {
                r.fail("Upvalue name count exceeds remaining bytecode");
                break;
            }
            p.upvalue_names.reserve(sizeupvals);
            for (uint32_t j = 0; j < sizeupvals && r.ok(); ++j) {
                p.upvalue_names.push_back(r.read_string_ref(strings));
            }
        }

        if (version >= 14 && r.ok()) {
            uint32_t extra_cnt = r.read_varint();
            if (extra_cnt > r.remaining() / 2) {
                r.fail("Extra data count exceeds remaining bytecode");
                break;
            }
            for (uint32_t j = 0; j < extra_cnt && r.ok(); ++j) {
                (void)r.read_u8();
                (void)r.read_varint();
            }
            if ((p.flags & 0x08u) != 0 && r.ok()) {
                (void)r.read_varint();
            }
            if (proto_byte_size > 0 && r.ok() && r.pos() != proto_body_start + proto_byte_size) {
                r.seek(proto_body_start + proto_byte_size);
            }
        }
    }

    if (!r.ok()) {
        res.error = r.error();
        return res;
    }

    uint32_t main_id = r.read_varint();
    if (!r.ok() || main_id >= proto_count) {
        res.error = r.ok() ? "Invalid main proto ID in Luau bytecode" : r.error();
        return res;
    }

    // Validate child indices and reject cycles/deep graphs before recursive expansion.
    std::vector<uint8_t> visit_state(proto_count, 0);
    for (const auto& kids : child_indices) {
        for (uint32_t kid : kids) {
            if (kid >= proto_count) {
                res.error = "Child prototype index is out of range";
                return res;
            }
        }
    }
    auto validate_tree = [&](auto&& self, uint32_t id, unsigned depth) -> bool {
        if (depth > 512 || visit_state[id] == 1) return false;
        if (visit_state[id] == 2) return true;
        visit_state[id] = 1;
        for (uint32_t kid : child_indices[id]) {
            if (!self(self, kid, depth + 1)) return false;
        }
        visit_state[id] = 2;
        return true;
    };
    for (uint32_t id = 0; id < proto_count; ++id) {
        if (!validate_tree(validate_tree, id, 0)) {
            res.error = "Invalid or excessively deep Luau prototype graph";
            return res;
        }
    }

    // Build recursive proto tree, mapping flat proto IDs to local child indices.
    size_t expanded_nodes = 0;
    constexpr size_t MAX_EXPANDED_PROTOS = 100000;
    auto build_tree = [&](auto&& self, uint32_t id) -> Proto {
        if (++expanded_nodes > MAX_EXPANDED_PROTOS) return Proto{};
        Proto node = protos[id];
        std::vector<uint32_t> kids = child_indices[id];
        node.p.clear();
        node.p.reserve(kids.size());
        for (uint32_t kid_global : kids) {
            if (expanded_nodes > MAX_EXPANDED_PROTOS) break;
            node.p.push_back(self(self, kid_global));
        }
        // Remap DUPCLOSURE constant proto indices from global proto ID to local child index.
        for (auto& k : node.constants) {
            if (auto* cl = std::get_if<ClosureConstant>(&k.value)) {
                size_t global_id = cl->proto_idx;
                for (size_t local_idx = 0; local_idx < kids.size(); ++local_idx) {
                    if (kids[local_idx] == global_id) {
                        cl->proto_idx = local_idx;
                        break;
                    }
                }
            }
        }
        return node;
    };

    res.main_proto = build_tree(build_tree, main_id);
    if (expanded_nodes > MAX_EXPANDED_PROTOS) {
        res.error = "Expanded Luau prototype graph exceeds safety limit";
        return res;
    }
    res.ok = true;
    return res;
}

} // namespace luau_dec
