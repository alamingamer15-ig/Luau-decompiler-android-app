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

    /** Disassemble a complete raw Luau bytecode file into readable instructions. */
    public static native String disassemble(byte[] bytecode);

    /** Dump the control-flow graph for a complete raw Luau bytecode file. */
    public static native String dumpCfg(byte[] bytecode);
}
