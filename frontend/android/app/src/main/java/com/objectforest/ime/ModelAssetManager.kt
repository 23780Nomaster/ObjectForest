package com.objectforest.ime

import android.content.Context
import android.os.Handler
import android.os.Looper
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileOutputStream
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors
import java.util.zip.GZIPInputStream

data class EngineStatus(
    val ready: Boolean,
    val progress: Int,
    val message: String,
    val modelLoaded: Boolean = false,
    val lexiconEntries: Int = 0,
    val error: String = ""
)

/**
 * Extracts bundled assets (model, gzipped lexicon, emoji table) into filesDir once per
 * app version, then loads the native engine. Listeners are notified on the main thread.
 */
object ModelAssetManager {
    const val ASSET_VERSION = 1
    const val MODEL_ASSET = "objectforest-base-q8_0.gguf"
    const val LEXICON_ASSET = "lexicon.tsv.gz"
    const val EMOJI_ASSET = "emoji_pinyin.tsv"
    const val LEXICON_FILE = "lexicon.tsv"

    private const val STAMP_FILE = ".asset_stamp"
    private const val BUFFER_SIZE = 64 * 1024

    private val lock = Any()
    private val executor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "of-asset-init").apply { isDaemon = true }
    }
    private val mainHandler = Handler(Looper.getMainLooper())
    private val listeners = CopyOnWriteArrayList<(EngineStatus) -> Unit>()

    @Volatile
    private var started = false

    @Volatile
    private var status = EngineStatus(false, 0, "尚未初始化")

    fun modelFile(ctx: Context): File = File(File(ctx.applicationContext.filesDir, "models"), MODEL_ASSET)
    fun lexiconFile(ctx: Context): File = File(ctx.applicationContext.filesDir, LEXICON_FILE)
    fun emojiFile(ctx: Context): File = File(ctx.applicationContext.filesDir, EMOJI_ASSET)
    fun userDbFile(ctx: Context): File = File(ctx.applicationContext.filesDir, "user_dict.db")

    val isReady: Boolean get() = status.ready
    val currentStatus: EngineStatus get() = status

    fun addListener(context: Context, listener: (EngineStatus) -> Unit) {
        val app = context.applicationContext
        if (!listeners.contains(listener)) listeners.add(listener)
        mainHandler.post {
            if (listeners.contains(listener)) listener(status)
        }
        start(app)
    }

    fun removeListener(listener: (EngineStatus) -> Unit) {
        listeners.remove(listener)
    }

    fun start(context: Context) {
        val app = context.applicationContext
        synchronized(lock) {
            if (started) return
            started = true
            executor.execute { runInit(app) }
        }
    }

    private fun update(newStatus: EngineStatus) {
        status = newStatus
        mainHandler.post {
            for (listener in listeners) {
                try {
                    listener(newStatus)
                } catch (_: Throwable) {
                }
            }
        }
    }

    private fun runInit(app: Context) {
        var ok = false
        try {
            val assets = app.assets
            val stampFile = File(app.filesDir, STAMP_FILE)
            val stamp = "v$ASSET_VERSION:${packageUpdateTime(app)}"
            val model = modelFile(app)
            val lexicon = lexiconFile(app)
            val emoji = emojiFile(app)

            val extracted = stampFile.isFile && runCatching { stampFile.readText() }.getOrNull() == stamp &&
                model.isFile && model.length() > 0 &&
                lexicon.isFile && lexicon.length() > 0 &&
                emoji.isFile && emoji.length() > 0

            if (extracted) {
                update(EngineStatus(false, 86, "资源已就绪，正在加载引擎…"))
            } else {
                update(EngineStatus(false, 4, "正在准备模型资源…"))
                model.parentFile?.mkdirs()
                atomicWrite(model) { out ->
                    assets.open(MODEL_ASSET).use { it.copyTo(out, BUFFER_SIZE) }
                }

                update(EngineStatus(false, 40, "正在解压词库（首次启动约需数秒）…"))
                atomicWrite(lexicon) { out ->
                    try {
                        assets.open(LEXICON_FILE).use { it.copyTo(out, BUFFER_SIZE) }
                    } catch (_: java.io.FileNotFoundException) {
                        val raw = BufferedInputStream(assets.open(LEXICON_ASSET), BUFFER_SIZE)
                        GZIPInputStream(raw, BUFFER_SIZE).use { gz -> gz.copyTo(out, BUFFER_SIZE) }
                    }
                }

                update(EngineStatus(false, 82, "正在准备表情词表…"))
                atomicWrite(emoji) { out ->
                    assets.open(EMOJI_ASSET).use { it.copyTo(out, BUFFER_SIZE) }
                }

                stampFile.writeText(stamp)
            }

            update(EngineStatus(false, 90, "正在加载引擎（词库 + 神经模型）…"))
            val threads = Runtime.getRuntime().availableProcessors().coerceIn(2, 8)
            val result = EngineBridge.init(
                model.absolutePath,
                lexicon.absolutePath,
                userDbFile(app).absolutePath,
                threads
            )
            if (!result.ok) {
                update(
                    EngineStatus(
                        false, 0,
                        "引擎初始化失败：${result.error.ifEmpty { "未知错误" }}",
                        error = result.error
                    )
                )
                return
            }
            ok = true
            val message = buildString {
                append("引擎就绪 · 词条 ")
                append(result.lexiconEntries)
                if (result.modelLoaded) append(" · 神经模型已加载") else append(" · 仅词库模式")
                if (result.error.isNotEmpty()) append("（${result.error}）")
            }
            update(
                EngineStatus(
                    true, 100, message,
                    modelLoaded = result.modelLoaded,
                    lexiconEntries = result.lexiconEntries,
                    error = result.error
                )
            )
        } catch (t: Throwable) {
            update(
                EngineStatus(
                    false, 0,
                    "资源准备失败：${t.message ?: t.javaClass.simpleName}",
                    error = t.message ?: "asset init failed"
                )
            )
        } finally {
            synchronized(lock) {
                // Failed init may be retried the next time a listener attaches.
                if (!ok) started = false
            }
        }
    }

    private inline fun atomicWrite(target: File, write: (BufferedOutputStream) -> Unit) {
        target.parentFile?.mkdirs()
        val tmp = File(target.parentFile, target.name + ".tmp")
        BufferedOutputStream(FileOutputStream(tmp), BUFFER_SIZE).use { out ->
            write(out)
            out.flush()
        }
        if (target.exists()) target.delete()
        if (!tmp.renameTo(target)) {
            tmp.copyTo(target, overwrite = true)
            tmp.delete()
        }
    }

    private fun packageUpdateTime(ctx: Context): Long = try {
        ctx.packageManager.getPackageInfo(ctx.packageName, 0).lastUpdateTime
    } catch (_: Throwable) {
        0L
    }
}
