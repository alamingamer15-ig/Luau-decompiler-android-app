#include "luau_dec/decompiler.hpp"
#include "luau_dec/disasm.hpp"
#include "luau_dec/parser.hpp"
#include "luau_dec/ir.hpp"
#include "luau_dec/naming.hpp"
#include "luau_dec/printer.hpp"
#include "luau_dec/proto.hpp"

#include <cassert>
#include <iostream>
#include <string>

using namespace luau_dec;

namespace {

uint32_t ins_abc(uint8_t op, uint8_t a, uint8_t b, uint8_t c) {
    return static_cast<uint32_t>(op) |
           (static_cast<uint32_t>(a) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(c) << 24);
}

uint32_t ins_ad(uint8_t op, uint8_t a, int16_t d) {
    return static_cast<uint32_t>(op) |
           (static_cast<uint32_t>(a) << 8) |
           (static_cast<uint32_t>(static_cast<uint16_t>(d)) << 16);
}

LuaConstant str_const(std::string s) {
    LuaConstant c;
    c.value = std::move(s);
    return c;
}

LuaConstant import_const(uint32_t id) {
    LuaConstant c;
    c.value = ImportConstant{id};
    return c;
}

// 1. Regression: OP_CALLFB (87) must be decoded and lifted as a call (not dropped).
void test_callfb_not_dropped() {
    Proto p;
    p.maxstacksize = 4;
    p.numparams = 1;
    p.constants.push_back(str_const("Action"));     // K0
    p.constants.push_back(str_const("FireServer")); // K1
    p.num_upvalues = 1;
    // GETUPVAL R1 U0
    p.code.push_back(ins_abc(9, 1, 0, 0));
    // GETTABLEKS R1 R1 K0
    p.code.push_back(ins_abc(15, 1, 1, 0));
    p.code.push_back(0);
    // MOVE R3 R0
    p.code.push_back(ins_abc(6, 3, 0, 0));
    // NAMECALL R1 R1 K1
    p.code.push_back(ins_abc(20, 1, 1, 0));
    p.code.push_back(1);
    // CALLFB R1 3 1 [feedback=0]
    p.code.push_back(ins_abc(87, 1, 3, 1));
    p.code.push_back(0);
    // RETURN R0 1
    p.code.push_back(ins_abc(22, 0, 1, 0));

    auto ir = decode_luau_ir(p);
    bool saw_call = false;
    for (const auto& i : ir.ins) {
        if (std::holds_alternative<InsCall>(i)) saw_call = true;
    }
    assert(saw_call && "OP_CALLFB must decode to InsCall");

    Block b = decompile_to_block(p);
    std::string out = print_block(b);
    assert(out.find(":FireServer(") != std::string::npos && "CALLFB method call must survive decompilation");
}

// 2. Regression: CALL A B 0 + RETURN A 0 in non-vararg function must NOT emit `return ...`.
void test_multret_call_return_no_ellipsis() {
    Proto p;
    p.maxstacksize = 3;
    p.numparams = 0;
    p.is_vararg = false;
    p.constants.push_back(str_const("workspace"));        // K0
    p.constants.push_back(import_const(0x40000000u));     // K1 = workspace
    p.constants.push_back(str_const("GetServerTimeNow")); // K2
    // GETIMPORT R0 K1
    p.code.push_back(ins_ad(12, 0, 1));
    p.code.push_back(0x40000000u);
    // NAMECALL R0 R0 K2
    p.code.push_back(ins_abc(20, 0, 0, 0));
    p.code.push_back(2);
    // CALL R0 2 0 (multret)
    p.code.push_back(ins_abc(21, 0, 2, 0));
    // RETURN R0 0 (return multret)
    p.code.push_back(ins_abc(22, 0, 0, 0));

    Block b = decompile_to_block(p);
    std::string out = print_block(b);
    assert(out.find("return ...") == std::string::npos && "Must not fabricate `return ...` for non-vararg multret call");
    assert(out.find("GetServerTimeNow") != std::string::npos && "Must preserve call name");
}

// 3. Regression: Outer variable rename must NOT leak into nested function shadowing the same name.
void test_nested_local_shadowing_in_naming() {
    Block root;
    // local v1 = game:GetService("RunService")
    root.push_back(Stat::local(
        {"v1"},
        {Expr::method(Expr::name("game"), "GetService", {Expr::str("RunService")})}
    ));
    // local fn = function(a1)
    //     local v1 = type(a1)
    //     if v1 ~= "number" then return 0 end
    //     return 1
    // end
    auto fb = std::make_shared<FuncBody>();
    fb->params = {"a1"};
    fb->body.push_back(Stat::local({"v1"}, {Expr::call(Expr::name("type"), {Expr::name("a1")})}));
    StatIf iff;
    iff.branches.push_back({
        Expr::binop(BinOp::Ne, Expr::name("v1"), Expr::str("number")),
        {Stat::ret({Expr::integer(0)})}
    });
    fb->body.push_back(Stat{std::move(iff)});
    fb->body.push_back(Stat::ret({Expr::integer(1)}));
    root.push_back(Stat::local({"fn"}, {Expr::func(fb)}));

    apply_semantic_naming(root);
    std::string out = print_block(root);
    assert(out.find("local RunService1 = game:GetService(\"RunService\")") != std::string::npos);
    assert(out.find("RunService1 ~=") == std::string::npos && "Outer RunService1 must NOT leak into nested function's shadowed local v1");
    assert(out.find("v1 ~= \"number\"") != std::string::npos);
}

// 4. Regression: Child function register colliding with captured parent upvalue name gets distinct name.
void test_child_register_vs_upvalue_collision() {
    Proto child;
    child.maxstacksize = 3;
    child.numparams = 0;
    child.num_upvalues = 1;
    // GETUPVAL R0 U0 (reads parent's captured R1)
    child.code.push_back(ins_abc(9, 0, 0, 0));
    // LOADN R1 42 (local R1 must NOT share name with U0!)
    child.code.push_back(ins_ad(4, 1, 42));
    // ADD R0 R0 R1
    child.code.push_back(ins_abc(33, 0, 0, 1));
    // RETURN R0 2
    child.code.push_back(ins_abc(22, 0, 2, 0));

    Proto parent;
    parent.maxstacksize = 4;
    parent.numparams = 0;
    parent.p.push_back(child);
    // LOADN R1 10
    parent.code.push_back(ins_ad(4, 1, 10));
    // NEWCLOSURE R2 0
    parent.code.push_back(ins_ad(19, 2, 0));
    // CAPTURE VAL R1
    parent.code.push_back(ins_abc(70, 0, 1, 0));
    // RETURN R2 2
    parent.code.push_back(ins_abc(22, 2, 2, 0));

    Block b = decompile_to_block(parent);
    std::string out = print_block(b);
    // Child must declare its own local (not overwrite v1).
    assert(out.find("variable1 = 42") == std::string::npos && "Child local R1 must NOT overwrite captured upvalue variable1");
    assert(out.find("42") != std::string::npos && "Child constant 42 must remain");
}

// 5. Regression: Multi-return CALL A B 3 assigns two registers.
void test_multi_return_call() {
    Proto p;
    p.maxstacksize = 4;
    p.numparams = 1;
    // CALL R0 1 3 (0 args, 2 results -> R0, R1)
    p.code.push_back(ins_abc(21, 0, 1, 3));
    // RETURN R0 3 (return R0, R1)
    p.code.push_back(ins_abc(22, 0, 3, 0));

    Block b = decompile_to_block(p);
    std::string out = print_block(b);
    assert(out.find("= a1()") != std::string::npos && "Multi-return call must be preserved");
    assert(out.find("return") != std::string::npos);
}

// 6. All 95 opcodes (0..94) have mnemonics, disassemble with notes, and decode without InsUnknown.
void test_all_95_opcodes_supported() {
    for (uint32_t op = 0; op < 95; ++op) {
        std::string name = luau_op_name(op);
        assert(!name.empty() && name != "?" && "Every opcode 0..94 must have a mnemonic");

        Proto p;
        p.maxstacksize = 8;
        p.numparams = 2;
        p.constants.push_back(str_const("field"));
        p.constants.push_back(str_const("method"));
        p.constants.push_back(str_const("member"));
        p.code.push_back(ins_abc(static_cast<uint8_t>(op), 0, 1, 2));
        if (luau_has_aux(op)) {
            p.code.push_back(0);
        }

        // Disassembly must succeed and emit a non-empty comment note after '; '.
        std::string dis = disassemble_luau_str(p, "test", false);
        auto semi = dis.find("; ", dis.find("[-]:"));
        assert(semi != std::string::npos);
        assert(semi + 2 < dis.size() && dis[semi + 2] != '\n' && "Opcode disassembly must include a note");

        // IR decoding must never produce InsUnknown for any opcode 0..94.
        Decoded dec = decode_luau_ir(p);
        assert(!std::holds_alternative<InsUnknown>(dec.ins[0]) && "No opcode 0..94 should decode to InsUnknown");
    }
}

// 7. Class & private field opcodes (86, 90, 91, 92, 93, 94) lift cleanly.
void test_class_and_private_field_opcodes() {
    Proto p;
    p.maxstacksize = 4;
    p.numparams = 1;
    p.constants.push_back(str_const("MyShape"));  // K0
    p.constants.push_back(str_const("greet"));    // K1
    p.constants.push_back(str_const("_secret"));  // K2
    // NEWCLASS R1 super=0xFF flags=0 [shape=K0]
    p.code.push_back(ins_abc(90, 1, 0xFF, 0));
    p.code.push_back(0);
    // NEWCLASSMEMBER R1 vis=0 val=R0 [member=K1]
    p.code.push_back(ins_abc(86, 1, 0, 0));
    p.code.push_back(1);
    // SETPRIVATEFIELD val=R0 obj=R1 [field=K2]
    p.code.push_back(ins_abc(94, 0, 1, 0));
    p.code.push_back(2);
    // GETPRIVATEFIELD dst=R2 obj=R1 [field=K2]
    p.code.push_back(ins_abc(93, 2, 1, 0));
    p.code.push_back(2);
    // RETURN R2 2
    p.code.push_back(ins_abc(22, 2, 2, 0));

    Block b = decompile_to_block(p);
    std::string out = print_block(b);
    assert(out.find("greet") != std::string::npos && "NEWCLASSMEMBER name must appear");
    assert(out.find("_secret") != std::string::npos && "GET/SETPRIVATEFIELD name must appear");
}

// 8. Default unknown variables use variable[N] and functions print as `function name()`.
void test_variable_naming_and_function_syntax() {
    Proto child;
    child.maxstacksize = 2;
    child.numparams = 0;
    child.code.push_back(ins_ad(4, 0, 123));     // LOADN R0 123
    child.code.push_back(ins_abc(22, 0, 2, 0));  // RETURN R0 2

    Proto p;
    p.maxstacksize = 4;
    p.numparams = 0;
    p.p.push_back(child);
    p.code.push_back(ins_ad(4, 0, 7));           // LOADN R0 7
    p.code.push_back(ins_ad(19, 1, 0));          // NEWCLOSURE R1 0
    p.code.push_back(ins_abc(21, 1, 1, 2));      // CALL R1 0 -> 1
    p.code.push_back(ins_abc(22, 0, 3, 0));      // RETURN R0, R1

    Block b = decompile_to_block(p);
    std::string out = print_block(b);
    assert(out.find("variable0") != std::string::npos && "Unknown variable must use variableN naming");
    assert(out.find("local v0") == std::string::npos && "Must not emit old vN naming");
    assert(out.find("function function_1()") != std::string::npos && "Function must print as `function function_1()`");
}

// 9. Service call chain folds into game:GetService("StarterGui"):SetCore("SetCoreGuiEnabled", false).
void test_service_chain_folding() {
    Proto p;
    p.maxstacksize = 5;
    p.numparams = 0;
    p.constants.push_back(str_const("game"));              // K0
    p.constants.push_back(import_const(0x40000000u));      // K1 = game
    p.constants.push_back(str_const("GetService"));        // K2
    p.constants.push_back(str_const("StarterGui"));        // K3
    p.constants.push_back(str_const("SetCore"));           // K4
    p.constants.push_back(str_const("SetCoreGuiEnabled")); // K5
    // GETIMPORT R0 K1 (game)
    p.code.push_back(ins_ad(12, 0, 1));
    p.code.push_back(0x40000000u);
    // LOADK R2 K3 ("StarterGui")
    p.code.push_back(ins_ad(5, 2, 3));
    // NAMECALL R0 R0 K2 (GetService)
    p.code.push_back(ins_abc(20, 0, 0, 0));
    p.code.push_back(2);
    // CALL R0 3 2 -> R0
    p.code.push_back(ins_abc(21, 0, 3, 2));
    // LOADK R2 K5 ("SetCoreGuiEnabled")
    p.code.push_back(ins_ad(5, 2, 5));
    // LOADB R3 false
    p.code.push_back(ins_abc(3, 3, 0, 0));
    // NAMECALL R0 R0 K4 (SetCore)
    p.code.push_back(ins_abc(20, 0, 0, 0));
    p.code.push_back(4);
    // CALL R0 4 1 (0 results)
    p.code.push_back(ins_abc(21, 0, 4, 1));
    // RETURN R0 1
    p.code.push_back(ins_abc(22, 0, 1, 0));

    Block b = decompile_to_block(p);
    std::string out = print_block(b);
    assert(out.find("game:GetService(\"StarterGui\"):SetCore(\"SetCoreGuiEnabled\", false)") != std::string::npos &&
           "Service call chain must fold cleanly into a single chained expression");
}

} // namespace

int main() {
    test_callfb_not_dropped();
    test_multret_call_return_no_ellipsis();
    test_nested_local_shadowing_in_naming();
    test_child_register_vs_upvalue_collision();
    test_multi_return_call();
    test_all_95_opcodes_supported();
    test_class_and_private_field_opcodes();
    test_variable_naming_and_function_syntax();
    test_service_chain_folding();
    std::cout << "All 9 reconstruction, opcode & formatting regression tests passed!\n";
    return 0;
}
