cmake_minimum_required(VERSION 3.18)
project(luau_decompiler LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Library-first build configuration (CLI & tests are optional and disabled on Android).
option(LUAU_DEC_BUILD_SHARED "Build luau_dec as a shared library (.so/.dll)" OFF)
option(LUAU_DEC_BUILD_JNI    "Build Android JNI shared library (libluau_dec_jni.so)" ${ANDROID})
option(LUAU_DEC_BUILD_CLI    "Build optional standalone CLI executable" OFF)
option(LUAU_DEC_BUILD_TESTS  "Build unit tests" OFF)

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

if (LUAU_DEC_BUILD_SHARED)
    add_library(luau_dec SHARED ${LUAU_DEC_SOURCES})
    target_compile_definitions(luau_dec PRIVATE LUAU_DEC_BUILDING_SHARED)
else()
    add_library(luau_dec STATIC ${LUAU_DEC_SOURCES})
endif()

set_target_properties(luau_dec PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(luau_dec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

if (MSVC)
    target_compile_options(luau_dec PRIVATE /W4)
else()
    target_compile_options(luau_dec PRIVATE -Wall -Wextra)
endif()

# Optional Android JNI wrapper (.so ready for System.loadLibrary("luau_dec_jni"))
if (LUAU_DEC_BUILD_JNI)
    add_library(luau_dec_jni SHARED android/luau_dec_jni.cpp)
    target_link_libraries(luau_dec_jni PRIVATE luau_dec)
    if (ANDROID)
        find_library(log-lib log)
        if (log-lib)
            target_link_libraries(luau_dec_jni PRIVATE ${log-lib})
        endif()
    endif()
endif()

# Optional desktop CLI executable (NOT built by default)
if (LUAU_DEC_BUILD_CLI)
    add_executable(luau-decompiler src/main.cpp)
    target_link_libraries(luau-decompiler PRIVATE luau_dec)
endif()

if (LUAU_DEC_BUILD_TESTS)
    enable_testing()
    add_executable(test_luau tests/test_luau.cpp)
    target_link_libraries(test_luau PRIVATE luau_dec)
    add_test(NAME test_luau COMMAND test_luau)
endif()
