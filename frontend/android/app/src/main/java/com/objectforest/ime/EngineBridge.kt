package com.objectforest.ime

import org.json.JSONArray
import org.json.JSONObject

data class EngineCandidate(
    val text: String,
    val score: Double,
    val source: String,
    val consumed: Int = 0
)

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

    private external fun nativeQueryT9(context: String, digits: String, topK: Int): String

    private external fun nativeQueryT9Pinyins(digits: String): String

    private external fun nativeCommit(pinyin: String, text: String)

    private external fun nativeSetMemoryPolicy(halfLifeDays: Int, minCount: Int)

    private external fun nativePinWord(pinyin: String, text: String, pinned: Boolean)

    private external fun nativeForgetWord(text: String)

    private external fun nativeRecordNegative(pinyin: String, word: String)

    private external fun nativeSetFuzzyFlags(flags: Int)

    private external fun nativeRecordPuncAction(appId: String, punctType: String, action: String)

    private external fun nativeShouldAutoPunct(appId: String, punctType: String): Boolean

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

    private fun parseCandidates(rawJson: String): List<EngineCandidate> {
        val arr = JSONArray(rawJson)
        val out = ArrayList<EngineCandidate>(arr.length())
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val text = o.optString("text", "")
            if (text.isEmpty()) continue
            out.add(
                EngineCandidate(
                    text = text,
                    score = o.optDouble("score", 0.0),
                    source = o.optString("source", ""),
                    consumed = o.optInt("consumed", 0)
                )
            )
        }
        return out
    }

    fun query(context: String, pinyin: String, topK: Int = 50): List<EngineCandidate> {
        if (!libraryLoaded) return emptyList()
        return try {
            parseCandidates(nativeQuery(context, pinyin, topK))
        } catch (t: Throwable) {
            emptyList()
        }
    }

    fun queryT9(context: String, digits: String, topK: Int = 50): List<EngineCandidate> {
        if (!libraryLoaded) return emptyList()
        return try {
            parseCandidates(nativeQueryT9(context, digits, topK))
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

    fun setMemoryPolicy(halfLifeDays: Int, minCount: Int) {
        if (!libraryLoaded) return
        try {
            nativeSetMemoryPolicy(halfLifeDays, minCount)
        } catch (_: Throwable) {
        }
    }

    fun pinWord(pinyin: String, text: String, pinned: Boolean = true) {
        if (!libraryLoaded) return
        try {
            nativePinWord(pinyin, text, pinned)
        } catch (_: Throwable) {
        }
    }

    fun forgetWord(text: String) {
        if (!libraryLoaded) return
        try {
            nativeForgetWord(text)
        } catch (_: Throwable) {
        }
    }

    fun recordNegative(pinyin: String, word: String) {
        if (!libraryLoaded) return
        try {
            nativeRecordNegative(pinyin, word)
        } catch (_: Throwable) {
        }
    }

    fun setFuzzyFlags(flags: Int) {
        if (!libraryLoaded) return
        try {
            nativeSetFuzzyFlags(flags)
        } catch (_: Throwable) {
        }
    }

    fun recordPuncAction(appId: String, punctType: String, action: String) {
        if (!libraryLoaded) return
        try {
            nativeRecordPuncAction(appId, punctType, action)
        } catch (_: Throwable) {
        }
    }

    fun shouldAutoPunct(appId: String, punctType: String): Boolean {
        if (!libraryLoaded) return false
        return try {
            nativeShouldAutoPunct(appId, punctType)
        } catch (_: Throwable) {
            false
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
