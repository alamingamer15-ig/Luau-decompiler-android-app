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

    const jsize len = env->GetArrayLength(bytecode);
    jbyte* elems = env->GetByteArrayElements(bytecode, nullptr);
    if (!elems && len > 0) {
        return nullptr;
    }

    try {
        const auto* data = reinterpret_cast<const uint8_t*>(elems);
        auto res = luau_dec::process_bytecode(
            std::span<const uint8_t>(data, static_cast<size_t>(len)),
            mode);

        if (elems) {
            env->ReleaseByteArrayElements(bytecode, elems, JNI_ABORT);
            elems = nullptr;
        }

        if (!res.ok) {
            jclass ex = env->FindClass("java/lang/RuntimeException");
            if (ex) env->ThrowNew(ex, res.error.c_str());
            return nullptr;
        }

        return env->NewStringUTF(res.output.c_str());
    } catch (const std::exception& error) {
        if (elems) {
            env->ReleaseByteArrayElements(bytecode, elems, JNI_ABORT);
        }
        jclass ex = env->FindClass("java/lang/RuntimeException");
        if (ex) env->ThrowNew(ex, error.what());
        return nullptr;
    } catch (...) {
        if (elems) {
            env->ReleaseByteArrayElements(bytecode, elems, JNI_ABORT);
        }
        jclass ex = env->FindClass("java/lang/RuntimeException");
        if (ex) env->ThrowNew(ex, "Unknown native decompiler error");
        return nullptr;
    }
}

} // namespace

// Java package: io.github.alamingamer15ig.luau_decompiler
// Java class: LuauDecompiler. Underscores in JNI names are encoded as _1.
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
