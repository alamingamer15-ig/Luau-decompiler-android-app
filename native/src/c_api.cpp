#include "luau_dec/c_api.h"
#include "luau_dec/engine.hpp"

#include <cstdlib>
#include <cstring>
#include <span>

namespace {

char* dup_cstr(const std::string& s) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (!out) return nullptr;
    std::memcpy(out, s.data(), s.size());
    out[s.size()] = '\0';
    return out;
}

char* run_c_api(const uint8_t* data, size_t len, luau_dec::Mode mode, char** err_out) {
    if (err_out) *err_out = nullptr;
    if (!data && len > 0) {
        if (err_out) *err_out = dup_cstr("Null bytecode pointer");
        return nullptr;
    }
    try {
        auto res = luau_dec::process_bytecode(std::span<const uint8_t>(data, len), mode);
        if (!res.ok) {
            if (err_out) *err_out = dup_cstr(res.error);
            return nullptr;
        }
        return dup_cstr(res.output);
    } catch (const std::exception& e) {
        if (err_out) *err_out = dup_cstr(e.what());
        return nullptr;
    } catch (...) {
        if (err_out) *err_out = dup_cstr("Unknown internal error");
        return nullptr;
    }
}

} // namespace

extern "C" {

char* luau_decompile(const uint8_t* data, size_t len, char** err_out) {
    return run_c_api(data, len, luau_dec::Mode::Decompile, err_out);
}

char* luau_disassemble(const uint8_t* data, size_t len, char** err_out) {
    return run_c_api(data, len, luau_dec::Mode::Disassemble, err_out);
}

char* luau_dump_cfg(const uint8_t* data, size_t len, char** err_out) {
    return run_c_api(data, len, luau_dec::Mode::Cfg, err_out);
}

void luau_free_string(char* str) {
    std::free(str);
}

} // extern "C"
