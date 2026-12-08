package io.github.dnfduelrecomp;

/** The import on the phone (games/dnfduel/import/dnfduel_import_jni.cpp): only in ImportActivity's process. */
final class Importer {
    static {
        System.loadLibrary("dnfduelimport");
    }

    /** Blocking: 0 when the game and its shaders are ready in dataDir, else see error(). */
    static native int run(int baseFd, String baseName, int updateFd, String updateName, String keysPath,
                          String titleKeysPath, String dataDir, String workDir, int jobs);

    /** Blocking: 0 when shaders are translated from an already-extracted romfs/Data + exefs/main. */
    static native int runShaders(String romfsDataDir, String mainPath, String dataDir, String workDir, int jobs);

    /** Blocking: returns sorted imported AOC indices into dataDir/aoc/<index>, or null on error (see error()). */
    static native int[] runDlc(int[] nspFds, String[] nspNames, String keysPath, String titleKeysPath, String dataDir);

    /** {phase, done, total}: 1 importing (MiB), 2 extracting shaders, 3 translating, 4 finishing, 5 done. */
    static native int[] progress();

    static native String error();

    static native void cancel();

    private Importer() {}
}
