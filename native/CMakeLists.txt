cmake_minimum_required(VERSION 3.16)
project(luau_decompiler LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(luau_dec_lib
    src/parser.cpp
    src/disasm.cpp
    src/printer.cpp
    src/ir.cpp
    src/decompiler.cpp
    src/engine.cpp
)
target_include_directories(luau_dec_lib PUBLIC include)
if (MSVC)
    target_compile_options(luau_dec_lib PUBLIC /W4)
else()
    target_compile_options(luau_dec_lib PUBLIC -Wall -Wextra)
endif()

add_executable(luau-decompiler src/main.cpp)
target_link_libraries(luau-decompiler PRIVATE luau_dec_lib)

enable_testing()
add_executable(test_luau tests/test_luau.cpp)
target_link_libraries(test_luau PRIVATE luau_dec_lib)
add_test(NAME test_luau COMMAND test_luau)
