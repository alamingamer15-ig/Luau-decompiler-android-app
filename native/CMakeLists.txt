cmake_minimum_required(VERSION 3.18)
project(luau_decompiler LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LUAU_DEC_SOURCES
    src/parser.cpp
    src/disasm.cpp
    src/printer.cpp
    src/ir.cpp
    src/decompiler.cpp
    src/engine.cpp
    src/c_api.cpp
    src/naming.cpp
)

add_library(luau_dec STATIC ${LUAU_DEC_SOURCES})
set_target_properties(luau_dec PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(luau_dec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(luau_dec PRIVATE -Wall -Wextra)

# JNI shared library (loaded via System.loadLibrary("luau_dec_jni"))
add_library(luau_dec_jni SHARED android/luau_dec_jni.cpp)
target_link_libraries(luau_dec_jni PRIVATE luau_dec)
if (ANDROID)
    find_library(log-lib log)
    if (log-lib)
        target_link_libraries(luau_dec_jni PRIVATE ${log-lib})
    endif()
endif()
