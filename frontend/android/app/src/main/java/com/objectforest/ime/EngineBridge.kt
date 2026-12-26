package com.objectforest.ime

import org.json.JSONArray
import org.json.JSONObject

data class EngineCandidate(val text: String, val score: Double, val source: String)

data class EngineInitResult(
    val ok: Boolean,
    val modelLoaded: Boolean,
    val lexiconEntries: Int,
    val error: String
)

/**
 * JNI facade over the in-process ObjectForest engine (llama.cpp + lexicon + user dict).
 * All native calls are serialized inside the bridge; callers should still use a single
 * background thread to keep the UI responsive.
 */
object EngineBridge {
    private val libraryLoaded: Boolean = runCatching {
        System.loadLibrary("objectforest_jni")
    }.isSuccess

    val isAvailable: Boolean get() = libraryLoaded

    private external fun nativeInit(
        modelPath: String, lexiconPath: String, userDbPath: String, threads: Int
    ): String

    private external fun nativeQuery(context: String, pinyin: String, topK: Int): String

    private external fun nativeQueryT9Pinyins(digits: String): String

    private external fun nativeCommit(pinyin: String, text: String)

    private external fun nativeReset()

    private external fun nativeRelease()

    fun init(
        modelPath: String,
        lexiconPath: String,
        userDbPath: String,
        threads: Int
    ): EngineInitResult {
        if (!libraryLoaded) {
            return EngineInitResult(false, false, 0, "native library unavailable (arm64-v8a only)")
        }
        return try {
            val obj = JSONObject(nativeInit(modelPath, lexiconPath, userDbPath, threads))
            EngineInitResult(
                ok = obj.optBoolean("ok", false),
                modelLoaded = obj.optBoolean("model_loaded", false),
                lexiconEntries = obj.optInt("lexicon_entries", 0),
                error = obj.optString("error", "")
            )
        } catch (t: Throwable) {
            EngineInitResult(false, false, 0, t.message ?: "init failed")
        }
    }

    fun query(context: String, pinyin: String, topK: Int = 50): List<EngineCandidate> {
        if (!libraryLoaded) return emptyList()
        return try {
            val arr = JSONArray(nativeQuery(context, pinyin, topK))
            val out = ArrayList<EngineCandidate>(arr.length())
            for (i in 0 until arr.length()) {
                val o = arr.optJSONObject(i) ?: continue
                val text = o.optString("text", "")
                if (text.isEmpty()) continue
                out.add(EngineCandidate(text, o.optDouble("score", 0.0), o.optString("source", "")))
            }
            out
        } catch (t: Throwable) {
            emptyList()
        }
    }

    fun queryT9Pinyins(digits: String): List<String> {
        if (!libraryLoaded) return emptyList()
        return try {
            val arr = JSONArray(nativeQueryT9Pinyins(digits))
            val out = ArrayList<String>(arr.length())
            for (i in 0 until arr.length()) {
                val s = arr.optString(i, "")
                if (s.isNotEmpty()) out.add(s)
            }
            out
        } catch (t: Throwable) {
            emptyList()
        }
    }

    fun commit(pinyin: String, text: String) {
        if (!libraryLoaded) return
        try {
            nativeCommit(pinyin, text)
        } catch (_: Throwable) {
        }
    }

    fun reset() {
        if (!libraryLoaded) return
        try {
            nativeReset()
        } catch (_: Throwable) {
        }
    }

    fun release() {
        if (!libraryLoaded) return
        try {
            nativeRelease()
        } catch (_: Throwable) {
        }
    }
}
