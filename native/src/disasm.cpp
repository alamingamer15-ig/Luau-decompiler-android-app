#include "luau_dec/disasm.hpp"
#include "luau_dec/parser.hpp"

#include <iomanip>
#include <sstream>

namespace luau_dec {

namespace {

constexpr const char* NAMES[95] = {
    "NOP", "BREAK", "LOADNIL", "LOADB", "LOADN", "LOADK", "MOVE", "GETGLOBAL", "SETGLOBAL", "GETUPVAL",
    "SETUPVAL", "CLOSEUPVALS", "GETIMPORT", "GETTABLE", "SETTABLE", "GETTABLEKS", "SETTABLEKS", "GETTABLEN",
    "SETTABLEN", "NEWCLOSURE", "NAMECALL", "CALL", "RETURN", "JUMP", "JUMPBACK", "JUMPIF", "JUMPIFNOT",
    "JUMPIFEQ", "JUMPIFLE", "JUMPIFLT", "JUMPIFNOTEQ", "JUMPIFNOTLE", "JUMPIFNOTLT", "ADD", "SUB", "MUL", "DIV",
    "MOD", "POW", "ADDK", "SUBK", "MULK", "DIVK", "MODK", "POWK", "AND", "OR", "ANDK", "ORK", "CONCAT", "NOT",
    "MINUS", "LENGTH", "NEWTABLE", "DUPTABLE", "SETLIST", "FORNPREP", "FORNLOOP", "FORGLOOP", "FORGPREP_INEXT",
    "FASTCALL3", "FORGPREP_NEXT", "NATIVECALL", "GETVARARGS", "DUPCLOSURE", "PREPVARARGS", "LOADKX", "JUMPX",
    "FASTCALL", "COVERAGE", "CAPTURE", "SUBRK", "DIVRK", "FASTCALL1", "FASTCALL2", "FASTCALL2K", "FORGPREP",
    "JUMPXEQKNIL", "JUMPXEQKB", "JUMPXEQKN", "JUMPXEQKS", "IDIV", "IDIVK", "GETUDATAKS", "SETUDATAKS",
    "NAMECALLUDATA", "NEWCLASSMEMBER", "CALLFB", "CMPPROTO", "FASTPCALL", "NEWCLASS", "CONSTRUCT",
    "FINCONSTRUCT", "GETPRIVATEFIELD", "SETPRIVATEFIELD",
};

const char* arith_sym(uint32_t op) {
    switch (op) {
        case 33: case 39: return "+";
        case 34: case 40: return "-";
        case 35: case 41: return "*";
        case 36: case 42: return "/";
        case 37: case 43: return "%";
        case 38: case 44: return "^";
        case 81: case 82: return "//";
        default: return "?";
    }
}

const char* ne_sym(bool has_aux, uint32_t aux) {
    return (has_aux && (aux >> 31) != 0) ? "~=" : "==";
}


const char* luau_builtin_name(uint32_t bfid) {
    static constexpr const char* kBuiltins[] = {
        "none", "assert",
        "math.abs", "math.acos", "math.asin", "math.atan2", "math.atan", "math.ceil", "math.cosh", "math.cos",
        "math.deg", "math.exp", "math.floor", "math.fmod", "math.frexp", "math.ldexp", "math.log10", "math.log",
        "math.max", "math.min", "math.modf", "math.pow", "math.rad", "math.sinh", "math.sin", "math.sqrt",
        "math.tanh", "math.tan",
        "bit32.arshift", "bit32.band", "bit32.bnot", "bit32.bor", "bit32.bxor", "bit32.btest", "bit32.extract",
        "bit32.lrotate", "bit32.lshift", "bit32.replace", "bit32.rrotate", "bit32.rshift",
        "type", "string.byte", "string.char", "string.len", "typeof", "string.sub",
        "math.clamp", "math.sign", "math.round",
        "rawset", "rawget", "rawequal", "table.insert", "table.unpack", "vector",
        "bit32.countlz", "bit32.countrz", "select", "rawlen",
        "bit32.extractk", "getmetatable", "setmetatable", "tonumber", "tostring",
        "bit32.byteswap",
        "buffer.readi8", "buffer.readu8", "buffer.writeu8", "buffer.readi16", "buffer.readu16", "buffer.writeu16",
        "buffer.readi32", "buffer.readu32", "buffer.writeu32", "buffer.readf32", "buffer.writef32",
        "buffer.readf64", "buffer.writef64",
        "vector.magnitude", "vector.normalize", "vector.cross", "vector.dot", "vector.floor", "vector.ceil",
        "vector.abs", "vector.sign", "vector.clamp", "vector.min", "vector.max",
        "math.lerp", "vector.lerp",
    };
    constexpr uint32_t N = sizeof(kBuiltins) / sizeof(kBuiltins[0]);
    return bfid < N ? kBuiltins[bfid] : "builtin";
}

std::string fmt_k(const Proto& f, uint32_t idx) {
    if (idx < f.constants.size()) return f.constants[idx].to_string();
    return "K" + std::to_string(idx);
}

} // namespace

const char* luau_op_name(uint32_t op) {
    return op < 95 ? NAMES[op] : "?";
}

void disassemble_luau(const Proto& f, const std::string& name, std::ostream& out, bool recursive) {
    out << "; Function:        " << name << "\n";
    out << "; Defined at line: " << f.linedefined << "\n";
    out << "; #Upvalues:       " << static_cast<int>(nups(f)) << "\n";
    out << "; #Parameters:     " << static_cast<int>(f.numparams) << "\n";
    out << "; Is_vararg:       " << static_cast<int>(f.is_vararg) << "\n";
    out << "; Max Stack Size:  " << static_cast<int>(f.maxstacksize) << "\n";
    out << "; #Constants:      " << f.constants.size() << "\n";
    for (size_t ki = 0; ki < f.constants.size(); ++ki) {
        out << ";   K" << ki << " = " << f.constants[ki].to_string() << "\n";
    }
    out << "\n";

    size_t pc = 0;
    while (pc < f.code.size()) {
        uint32_t ins = f.code[pc];
        uint32_t op = ins & 0xFFu;
        uint32_t a = (ins >> 8) & 0xFFu;
        uint32_t b = (ins >> 16) & 0xFFu;
        uint32_t c = (ins >> 24) & 0xFFu;
        int32_t d = static_cast<int32_t>(ins) >> 16;
        bool has_aux = luau_has_aux(op);
        uint32_t aux = (has_aux && pc + 1 < f.code.size()) ? f.code[pc + 1] : 0;
        int64_t target = static_cast<int64_t>(pc) + 1 + static_cast<int64_t>(d);

        std::ostringstream note;
        switch (op) {
            case 0: // NOP
                note << "nop";
                break;
            case 1: // BREAK
                note << "break";
                break;
            case 2: // LOADNIL
                note << "R" << a << " := nil";
                break;
            case 3: // LOADB
                note << "R" << a << " := " << (b != 0 ? "true" : "false");
                if (c != 0) note << "; goto " << (pc + 1 + c);
                break;
            case 4: // LOADN
                note << "R" << a << " := " << d;
                break;
            case 5: // LOADK
                note << "R" << a << " := " << fmt_k(f, static_cast<uint16_t>(d));
                break;
            case 6: // MOVE
                note << "R" << a << " := R" << b;
                break;
            case 7: // GETGLOBAL
                note << "R" << a << " := _G[" << fmt_k(f, aux) << "]";
                break;
            case 8: // SETGLOBAL
                note << "_G[" << fmt_k(f, aux) << "] := R" << a;
                break;
            case 9: // GETUPVAL
                note << "R" << a << " := U" << b;
                break;
            case 10: // SETUPVAL
                note << "U" << b << " := R" << a;
                break;
            case 11: // CLOSEUPVALS
                note << "close R" << a << "..";
                break;
            case 12: { // GETIMPORT
                uint32_t count = (aux >> 30);
                if (count > 3) count = 3;
                uint32_t ids[3] = {(aux >> 20) & 1023u, (aux >> 10) & 1023u, aux & 1023u};
                note << "R" << a << " := ";
                for (uint32_t j = 0; j < count; ++j) {
                    if (j > 0) note << ".";
                    note << fmt_k(f, ids[j]);
                }
                break;
            }
            case 13: // GETTABLE
                note << "R" << a << " := R" << b << "[R" << c << "]";
                break;
            case 14: // SETTABLE
                note << "R" << b << "[R" << c << "] := R" << a;
                break;
            case 15: // GETTABLEKS
                note << "R" << a << " := R" << b << "[" << fmt_k(f, aux) << "]";
                break;
            case 16: // SETTABLEKS
                note << "R" << b << "[" << fmt_k(f, aux) << "] := R" << a;
                break;
            case 17: // GETTABLEN
                note << "R" << a << " := R" << b << "[" << (c + 1) << "]";
                break;
            case 18: // SETTABLEN
                note << "R" << b << "[" << (c + 1) << "] := R" << a;
                break;
            case 19: // NEWCLOSURE
                note << "R" << a << " := closure(child " << d << ")";
                break;
            case 20: // NAMECALL
                note << "R" << (a + 1) << " := R" << b << "; R" << a << " := R" << b << "[" << fmt_k(f, aux) << "]";
                break;
            case 21: // CALL
                note << "R" << a << "(" << (b == 0 ? std::string("...") : std::to_string(b - 1))
                     << " args, " << (c == 0 ? std::string("all") : std::to_string(static_cast<int>(c) - 1))
                     << " results)";
                break;
            case 22: // RETURN
                note << "return R" << a << " (" << (b == 0 ? std::string("...") : std::to_string(b - 1)) << " values)";
                break;
            case 23: case 24: // JUMP, JUMPBACK
                note << "goto " << target;
                break;
            case 25: case 26: // JUMPIF, JUMPIFNOT
                note << "if " << (op == 26 ? "not " : "") << "R" << a << " then goto " << target;
                break;
            case 27: case 28: case 29: case 30: case 31: case 32: {
                static constexpr const char* syms[6] = {"==", "<=", "<", "~=", ">", ">="};
                note << "if R" << a << " " << syms[op - 27] << " R" << aux << " then goto " << target;
                break;
            }
            case 33: case 34: case 35: case 36: case 37: case 38: case 81:
                note << "R" << a << " := R" << b << " " << arith_sym(op) << " R" << c;
                break;
            case 39: case 40: case 41: case 42: case 43: case 44: case 82:
                note << "R" << a << " := R" << b << " " << arith_sym(op) << " " << fmt_k(f, c);
                break;
            case 45: case 46:
                note << "R" << a << " := R" << b << " " << (op == 45 ? "and" : "or") << " R" << c;
                break;
            case 47: case 48:
                note << "R" << a << " := R" << b << " " << (op == 47 ? "and" : "or") << " " << fmt_k(f, c);
                break;
            case 49: // CONCAT
                note << "R" << a << " := R" << b << " .. ... .. R" << c;
                break;
            case 50: note << "R" << a << " := not R" << b; break;
            case 51: note << "R" << a << " := -R" << b; break;
            case 52: note << "R" << a << " := #R" << b; break;
            case 53: note << "R" << a << " := {}"; break;
            case 54: note << "R" << a << " := copy of " << fmt_k(f, static_cast<uint16_t>(d)); break;
            case 55: // SETLIST
                note << "R" << a << "[" << aux << " + i] := R" << b << " + i, 0 <= i < "
                     << (c == 0 ? std::string("top") : std::to_string(c - 1));
                break;
            case 56: // FORNPREP
                note << "prepare R" << a << "..R" << (a + 2) << "; if no iterations then goto " << target;
                break;
            case 57: // FORNLOOP
                note << "R" << (a + 2) << " += R" << (a + 1) << "; if loop continues then goto " << target;
                break;
            case 58: // FORGLOOP
                note << "R" << (a + 3) << ".. := R" << a << "(R" << (a + 1) << ", R" << (a + 2)
                     << "); if R" << (a + 3) << " ~= nil then goto " << target;
                break;
            case 59: case 61: case 76:
                note << "goto " << target;
                break;
            case 62: // NATIVECALL
                note << "nativecall";
                break;
            case 63: // GETVARARGS
                note << "R" << a << " .. := ...";
                break;
            case 64: // DUPCLOSURE
                note << "R" << a << " := closure(" << fmt_k(f, static_cast<uint16_t>(d)) << ")";
                break;
            case 65: // PREPVARARGS
                note << "prepvarargs " << a;
                break;
            case 66: // LOADKX
                note << "R" << a << " := " << fmt_k(f, aux);
                break;
            case 67: // JUMPX
                note << "goto " << (static_cast<int64_t>(pc) + 1 + (static_cast<int32_t>(ins) >> 8));
                break;
            case 70: { // CAPTURE
                static constexpr const char* kinds[3] = {"value", "reference", "upvalue"};
                note << "capture " << (a < 3 ? kinds[a] : "?") << " " << b;
                break;
            }
            case 71: case 72: // SUBRK, DIVRK
                note << "R" << a << " := " << fmt_k(f, b) << " " << (op == 71 ? "-" : "/") << " R" << c;
                break;
            case 77: // JUMPXEQKNIL
                note << "if R" << a << " " << ne_sym(has_aux, aux) << " nil then goto " << target;
                break;
            case 78: // JUMPXEQKB
                note << "if R" << a << " " << ne_sym(has_aux, aux) << " " << ((aux & 1) ? "true" : "false")
                     << " then goto " << target;
                break;
            case 79: case 80: // JUMPXEQKN, JUMPXEQKS
                note << "if R" << a << " " << ne_sym(has_aux, aux) << " " << fmt_k(f, aux & 0xFFFFFFu)
                     << " then goto " << target;
                break;
            case 60: // FASTCALL3
                note << "fastcall " << luau_builtin_name(a) << "(R" << b << ", R" << (aux & 0xFFu)
                     << ", R" << ((aux >> 8) & 0xFFu) << "); else goto " << (pc + 2 + c);
                break;
            case 68: // FASTCALL
                note << "fastcall " << luau_builtin_name(a) << "; else goto " << (pc + 1 + c);
                break;
            case 73: // FASTCALL1
                note << "fastcall " << luau_builtin_name(a) << "(R" << b << "); else goto " << (pc + 1 + c);
                break;
            case 74: // FASTCALL2
                note << "fastcall " << luau_builtin_name(a) << "(R" << b << ", R" << (aux & 0xFFu)
                     << "); else goto " << (pc + 2 + c);
                break;
            case 75: // FASTCALL2K
                note << "fastcall " << luau_builtin_name(a) << "(R" << b << ", " << fmt_k(f, aux)
                     << "); else goto " << (pc + 2 + c);
                break;
            case 69: // COVERAGE
                note << "coverage " << (static_cast<int32_t>(ins) >> 8);
                break;
            case 83: // GETUDATAKS
                note << "R" << a << " := R" << b << "[" << fmt_k(f, aux & 0xFFFFu) << "] (udata slot " << (aux >> 16) << ")";
                break;
            case 84: // SETUDATAKS
                note << "R" << b << "[" << fmt_k(f, aux & 0xFFFFu) << "] := R" << a << " (udata slot " << (aux >> 16) << ")";
                break;
            case 85: // NAMECALLUDATA
                note << "R" << (a + 1) << " := R" << b << "; R" << a << " := R" << b
                     << "[" << fmt_k(f, aux & 0xFFFFu) << "] (udata slot " << (aux >> 16) << ")";
                break;
            case 86: // NEWCLASSMEMBER
                note << "class R" << a << " member " << fmt_k(f, aux) << " (vis=" << b << ", val=R" << c << ")";
                break;
            case 87: // CALLFB
                note << "R" << a << "(" << (b == 0 ? std::string("...") : std::to_string(b - 1))
                     << " args, " << (c == 0 ? std::string("all") : std::to_string(static_cast<int>(c) - 1))
                     << " results) [fb " << aux << "]";
                break;
            case 88: // CMPPROTO
                note << "if proto(R" << a << ") ~= P" << aux << " then goto " << target;
                break;
            case 89: // FASTPCALL
                note << "fastpcall " << a << "; else goto " << (pc + 1 + c);
                break;
            case 90: // NEWCLASS
                note << "R" << a << " := newclass(super="
                     << (b == 0xFFu ? std::string("none") : ("R" + std::to_string(b)))
                     << ", flags=" << c << ", shape=" << fmt_k(f, aux) << ")";
                break;
            case 91: // CONSTRUCT
                note << "R" << a << " := construct(R" << b << ", n=" << c << ", fb=" << aux << ")";
                break;
            case 92: // FINCONSTRUCT
                note << "finconstruct R" << a << "; else goto " << (pc + 1 + c);
                break;
            case 93: // GETPRIVATEFIELD
                note << "R" << a << " := R" << b << "." << fmt_k(f, aux & 0xFFFFFFu)
                     << ((aux >> 31) != 0 ? " [static]" : "");
                break;
            case 94: // SETPRIVATEFIELD
                note << "R" << b << "." << fmt_k(f, aux & 0xFFFFFFu) << " := R" << a
                     << ((aux >> 31) != 0 ? " [static]" : "");
                break;
            default:
                break;
        }

        std::ostringstream args;
        args << a << " " << b << " " << c;
        if (has_aux) args << " [" << aux << "]";

        out << std::setw(5) << pc << " [-]: "
            << std::left << std::setw(14) << luau_op_name(op) << " "
            << std::left << std::setw(16) << args.str()
            << "; " << note.str() << "\n" << std::right;

        pc += has_aux ? 2 : 1;
    }
    out << "\n";

    if (recursive) {
        for (size_t i = 0; i < f.p.size(); ++i) {
            std::string subname = name.empty() ? std::to_string(i) : (name + "_" + std::to_string(i));
            disassemble_luau(f.p[i], subname, out, true);
        }
    }
}

std::string disassemble_luau_str(const Proto& f, const std::string& name, bool recursive) {
    std::ostringstream oss;
    disassemble_luau(f, name, oss, recursive);
    return oss.str();
}

} // namespace luau_dec
