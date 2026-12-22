#include "luau_dec/ast.hpp"
#include "luau_dec/naming.hpp"
#include "luau_dec/printer.hpp"

#include <cassert>
#include <iostream>
#include <string>

using namespace luau_dec;

static ExprPtr prop(ExprPtr base, const std::string& key) {
    return Expr::index(std::move(base), Expr::str(key));
}

static ExprPtr req(ExprPtr arg) {
    return Expr::call(Expr::name("require"), {std::move(arg)});
}

static void expect_contains(const std::string& out, const std::string& needle, const char* test_name) {
    if (out.find(needle) == std::string::npos) {
        std::cerr << "FAIL [" << test_name << "]: expected to find `" << needle << "` in:\n" << out << "\n";
        std::exit(1);
    }
}

int main() {
    // Test 1-3: Simple instance, instance property, multiple properties, PascalCase normalization
    {
        Block b;
        b.push_back(Stat::local({"v1"}, {prop(Expr::name("workspace"), "part")}));
        b.push_back(Stat::local({"v2"}, {prop(prop(Expr::name("workspace"), "part"), "Size")}));
        b.push_back(Stat::local({"v3"}, {prop(prop(Expr::name("workspace"), "Camera"), "FieldOfView")}));
        b.push_back(Stat::call(Expr::call(Expr::name("print"), {Expr::name("v1"), Expr::name("v2"), Expr::name("v3")})));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local Part1 = workspace.part", "simple_instance");
        expect_contains(out, "local Part1Size = workspace.part.Size", "instance_property");
        expect_contains(out, "local Camera1FieldOfView = workspace.Camera.FieldOfView", "multiple_properties");
        expect_contains(out, "print(Part1, Part1Size, Camera1FieldOfView)", "consistent_refs");
    }

    // Test 4: require() with instance reference
    {
        Block b;
        b.push_back(Stat::local({"v3"}, {req(prop(Expr::name("workspace"), "ModuleScript"))}));
        b.push_back(Stat::call(Expr::call(Expr::name("v3"), {})));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local ModuleScript1 = require(workspace.ModuleScript)", "require_instance");
        expect_contains(out, "ModuleScript1()", "require_ref_update");
    }

    // Test 5: Multiple distinct instances with identical base names
    {
        Block b;
        b.push_back(Stat::local({"v1"}, {prop(Expr::name("workspace"), "Part")}));
        b.push_back(Stat::local({"v2"}, {prop(prop(Expr::name("game"), "ReplicatedStorage"), "Part")}));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local Part1 = workspace.Part", "dup_name_1");
        expect_contains(out, "local Part2 = game.ReplicatedStorage.Part", "dup_name_2");
    }

    // Test 6: Repeated references to the same instance reuse the same number
    {
        Block b;
        b.push_back(Stat::local({"v1"}, {prop(Expr::name("workspace"), "Part")}));
        b.push_back(Stat::local({"v2"}, {prop(Expr::name("v1"), "Size")}));
        b.push_back(Stat::local({"v3"}, {prop(prop(Expr::name("workspace"), "Part"), "Position")}));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local Part1 = workspace.Part", "repeat_base");
        expect_contains(out, "local Part1Size = Part1.Size", "repeat_via_var");
        expect_contains(out, "local Part1Position = workspace.Part.Position", "repeat_via_path");
    }

    // Test 7: Variable-name collisions
    {
        Block b;
        b.push_back(Stat::local({"Part1"}, {Expr::integer(99)}));
        b.push_back(Stat::local({"v1"}, {prop(Expr::name("workspace"), "Part")}));
        b.push_back(Stat::local({"v2"}, {prop(prop(Expr::name("workspace"), "Part"), "Size")}));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local Part1 = 99", "collision_existing");
        expect_contains(out, "local Part2 = workspace.Part", "collision_avoided");
        expect_contains(out, "local Part2Size = workspace.Part.Size", "collision_prop_reuses_2");
    }

    // Test 8: Expressions that cannot be confidently named stay unchanged
    {
        Block b;
        b.push_back(Stat::local({"v1"}, {Expr::integer(123)}));
        b.push_back(Stat::local({"v2"}, {Expr::binop(BinOp::Add, Expr::name("a"), Expr::name("b"))}));
        b.push_back(Stat::local({"v3"}, {Expr::call(Expr::name("foo"), {})}));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local v1 = 123", "fallback_int");
        expect_contains(out, "local v2 = a + b", "fallback_arith");
        expect_contains(out, "local v3 = foo()", "fallback_call");
    }

    // Test 9: Nested property chains
    {
        Block b;
        ExprPtr p = prop(prop(prop(prop(Expr::name("workspace"), "Folder"), "Model"), "Part"), "Position");
        b.push_back(Stat::local({"v1"}, {p}));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local Part1Position = workspace.Folder.Model.Part.Position", "nested_chain");
    }

    // Test 10: Function naming (known/debug name preserved, unknown -> function_N, nested functions, consistent calls)
    {
        Block b;
        auto known_fn = std::make_shared<FuncBody>();
        known_fn->debug_name = "initialize";
        b.push_back(Stat::local({"v1"}, {Expr::func(known_fn)}));

        auto anon1 = std::make_shared<FuncBody>();
        auto nested = std::make_shared<FuncBody>();
        anon1->body.push_back(Stat::local({"v3"}, {Expr::func(nested)}));
        anon1->body.push_back(Stat::call(Expr::call(Expr::name("v3"), {})));
        b.push_back(Stat::local({"v2"}, {Expr::func(anon1)}));

        auto anon2 = std::make_shared<FuncBody>();
        b.push_back(Stat::local({"v4"}, {Expr::func(anon2)}));

        b.push_back(Stat::call(Expr::call(Expr::name("v1"), {})));
        b.push_back(Stat::call(Expr::call(Expr::name("v2"), {})));
        b.push_back(Stat::call(Expr::call(Expr::name("v4"), {})));

        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local initialize = function()", "known_func_name");
        expect_contains(out, "local function_1 = function()", "nested_func_name");
        expect_contains(out, "function_1()", "nested_func_ref");
        expect_contains(out, "local function_2 = function()", "anon_func_1");
        expect_contains(out, "local function_3 = function()", "anon_func_2");
        expect_contains(out, "initialize()", "known_func_ref");
        expect_contains(out, "function_2()", "anon_func_1_ref");
        expect_contains(out, "function_3()", "anon_func_2_ref");
    }

    // Test 11: Method call naming ([MethodName][Number])
    {
        Block b;
        b.push_back(Stat::local({"v1"}, {Expr::method(Expr::name("workspace"), "GetServerTimeNow", {})}));
        b.push_back(Stat::local({"v2"}, {Expr::method(Expr::name("workspace"), "GetServerTimeNow", {})}));
        b.push_back(Stat::call(Expr::call(Expr::name("print"), {Expr::name("v1"), Expr::name("v2")})));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local GetServerTimeNow1 = workspace:GetServerTimeNow()", "method_call_1");
        expect_contains(out, "local GetServerTimeNow2 = workspace:GetServerTimeNow()", "method_call_2");
        expect_contains(out, "print(GetServerTimeNow1, GetServerTimeNow2)", "method_call_refs");
    }

    // Test 12: Table constructor naming (info[Number])
    {
        Block b;
        b.push_back(Stat::local({"v1"}, {Expr::table()}));
        b.push_back(Stat::local({"v2"}, {Expr::table({TableField::name_field("x", Expr::integer(1))})}));
        b.push_back(Stat::assign({Expr::index(Expr::name("v1"), Expr::str("a"))}, {Expr::name("v2")}));
        apply_semantic_naming(b);
        std::string out = print_block(b, 0);
        expect_contains(out, "local info1 = {}", "table_info_1");
        expect_contains(out, "local info2 = { x = 1 }", "table_info_2");
        expect_contains(out, "info1.a = info2", "table_info_refs");
    }

    std::cout << "All semantic naming tests passed!\n";
    return 0;
}
