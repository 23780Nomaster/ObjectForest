package com.objectforest.ime

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.provider.Settings
import android.view.inputmethod.InputMethodManager
import android.widget.ProgressBar
import android.widget.TextView

class MainActivity : Activity() {

    private lateinit var tvImeState: TextView
    private lateinit var progressEngine: ProgressBar
    private lateinit var tvEngineStatus: TextView

    private val assetListener: (EngineStatus) -> Unit = { status ->
        progressEngine.progress = status.progress
        tvEngineStatus.text = status.message
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)
        tvImeState = findViewById(R.id.tvImeState)
        progressEngine = findViewById(R.id.progressEngine)
        tvEngineStatus = findViewById(R.id.tvEngineStatus)

        findViewById<android.view.View>(R.id.btnEnable).setOnClickListener {
            try {
                startActivity(Intent(Settings.ACTION_INPUT_METHOD_SETTINGS))
            } catch (_: Throwable) {
                startActivity(Intent(Settings.ACTION_SETTINGS))
            }
        }
        findViewById<android.view.View>(R.id.btnSwitch).setOnClickListener {
            val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
            imm?.showInputMethodPicker()
        }
    }

    override fun onStart() {
        super.onStart()
        refreshImeState()
        ModelAssetManager.addListener(this, assetListener)
    }

    override fun onResume() {
        super.onResume()
        refreshImeState()
    }

    override fun onStop() {
        super.onStop()
        ModelAssetManager.removeListener(assetListener)
    }

    private fun refreshImeState() {
        val enabled = isOurImeEnabled()
        val selected = isOurImeSelected()
        tvImeState.text = when {
            selected -> "状态：已启用，并设为当前输入法"
            enabled -> "状态：已启用，请点击“切换输入法”选择 ObjectForest"
            else -> "状态：未启用，请先点击“启用输入法”"
        }
    }

    private fun isOurImeEnabled(): Boolean {
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
            ?: return false
        return runCatching {
            imm.enabledInputMethodList.any { it.packageName == packageName }
        }.getOrDefault(false)
    }

    private fun isOurImeSelected(): Boolean {
        return runCatching {
            val current = Settings.Secure.getString(
                contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD
            )
            current != null && current.startsWith(IME_ID_PREFIX)
        }.getOrDefault(false)
    }

    private companion object {
        const val IME_ID_PREFIX = "com.objectforest.ime/"
    }
}
