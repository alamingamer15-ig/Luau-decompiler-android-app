package io.github.alamingamer15ig.luau_decompiler;

/** Java entry point for the native Luau bytecode engine. */
public final class LuauDecompiler {
    static {
        System.loadLibrary("luau_dec_jni");
    }

    private LuauDecompiler() {
    }

    /** Decompile a complete raw Luau bytecode file into reconstructed Luau source. */
    public static native String decompile(byte[] bytecode);
}
