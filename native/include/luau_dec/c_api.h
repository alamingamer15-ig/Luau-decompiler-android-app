#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
  #ifdef LUAU_DEC_BUILDING_SHARED
    #define LUAU_DEC_API __declspec(dllexport)
  #else
    #define LUAU_DEC_API
  #endif
#elif defined(__GNUC__) || defined(__clang__)
  #define LUAU_DEC_API __attribute__((visibility("default")))
#else
  #define LUAU_DEC_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Decompile raw Luau bytecode (v3..v14, including Roblox x227 opcode encoding).
// Returns a NUL-terminated heap string that MUST be freed with luau_free_string().
// On error, returns NULL and (if err_out != NULL) writes an error message to *err_out
// (also freed with luau_free_string()).
LUAU_DEC_API char* luau_decompile(const uint8_t* data, size_t len, char** err_out);

// Disassemble raw Luau bytecode to a NUL-terminated heap string.
// Free the returned string (and *err_out if set) with luau_free_string().
LUAU_DEC_API char* luau_disassemble(const uint8_t* data, size_t len, char** err_out);

// Dump the root prototype CFG in Graphviz DOT format.
// Free the returned string (and *err_out if set) with luau_free_string().
LUAU_DEC_API char* luau_dump_cfg(const uint8_t* data, size_t len, char** err_out);

// Free any string returned by luau_decompile, luau_disassemble, or luau_dump_cfg.
LUAU_DEC_API void luau_free_string(char* str);

#ifdef __cplusplus
}
#endif
