package sfm.engine

/**
 * Kotlin binding of libcolmap_android.so, COLMAP for camera poses (see native/include/sfm_api.h for the options).
 * The library never lets a C++ exception escape; failures come back as codes.
 * run() blocks: call it from a worker thread; cancel() may be called from any thread.
 */
object SfmNative {
    init {
        System.loadLibrary("colmap_android")
    }

    const val OK = 0
    const val ERR_ARGS = 1
    const val ERR_INPUT = 2
    const val ERR_FAILED = 3
    const val ERR_CANCELLED = 4
    const val ERR_INTERNAL = 5

    val STAGES = arrayOf("setup", "features", "matching", "mapping", "output")

    fun interface Listener {
        /** Called on the thread that called run(), at most ~5 times per second. */
        fun onProgress(stage: Int, fraction: Double, message: String)
    }

    @JvmStatic external fun version(): String
    @JvmStatic external fun create(): Long
    @JvmStatic external fun run(handle: Long, options: String, listener: Listener?): Int
    @JvmStatic external fun cancel(handle: Long)
    @JvmStatic external fun lastError(handle: Long): String
    @JvmStatic external fun report(handle: Long): String
    @JvmStatic external fun destroy(handle: Long)
}
