#include "luau_dec/engine.hpp"

#include <jni.h>
#include <cstdint>
#include <span>
#include <string>

namespace {

jstring run_jni(JNIEnv* env, jbyteArray bytecode, luau_dec::Mode mode) {
    if (!bytecode) {
        jclass ex = env->FindClass("java/lang/IllegalArgumentException");
        if (ex) env->ThrowNew(ex, "Bytecode array is null");
        return nullptr;
    }

    jsize len = env->GetArrayLength(bytecode);
    jbyte* elems = env->GetByteArrayElements(bytecode, nullptr);
    if (!elems && len > 0) {
        return nullptr;
    }

    auto res = luau_dec::process_bytecode(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(elems), static_cast<size_t>(len)),
        mode);

    if (elems) {
        env->ReleaseByteArrayElements(bytecode, elems, JNI_ABORT);
    }

    if (!res.ok) {
        jclass ex = env->FindClass("java/lang/RuntimeException");
        if (ex) env->ThrowNew(ex, res.error.c_str());
        return nullptr;
    }

    return env->NewStringUTF(res.output.c_str());
}

} // namespace

// JNI names must encode the actual Java package. The underscore in
// "luau_decompiler" is escaped as "_1" per the JNI naming convention.
extern "C" {

JNIEXPORT jstring JNICALL
Java_io_github_alamingamer15ig_luau_1decompiler_LuauDecompiler_decompile(
        JNIEnv* env, jclass /*clazz*/, jbyteArray bytecode) {
    return run_jni(env, bytecode, luau_dec::Mode::Decompile);
}

JNIEXPORT jstring JNICALL
Java_io_github_alamingamer15ig_luau_1decompiler_LuauDecompiler_disassemble(
        JNIEnv* env, jclass /*clazz*/, jbyteArray bytecode) {
    return run_jni(env, bytecode, luau_dec::Mode::Disassemble);
}

JNIEXPORT jstring JNICALL
Java_io_github_alamingamer15ig_luau_1decompiler_LuauDecompiler_dumpCfg(
        JNIEnv* env, jclass /*clazz*/, jbyteArray bytecode) {
    return run_jni(env, bytecode, luau_dec::Mode::Cfg);
}

} // extern "C"
