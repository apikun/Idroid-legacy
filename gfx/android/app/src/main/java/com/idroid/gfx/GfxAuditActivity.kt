package com.idroid.gfx

import android.app.Activity
import android.os.Bundle
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.widget.TextView

/**
 * Runs the Milestone 5/6 graphics audit (gfx/android/gfx_device_audit.cpp)
 * against the real Android display stack: SurfaceView -> ANativeWindow ->
 * EGL -> GLES driver -> eglSwapBuffers, plus readback verification.
 *
 * Results land in logcat under the "gfx-device-audit" tag:
 *   AUDIT item=... result=PASS|FAIL
 *   AUDIT-VERDICT ALL-PASS | <N>-FAILURES
 * The activity title shows the final verdict.
 */
class GfxAuditActivity : Activity(), SurfaceHolder.Callback {

    private lateinit var surfaceView: SurfaceView
    private lateinit var statusView: TextView
    private var audited = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        surfaceView = SurfaceView(this)
        statusView = TextView(this)
        statusView.text = "gfx audit: waiting for surface…"
        setContentView(surfaceView)
        addContentView(
            statusView,
            android.widget.FrameLayout.LayoutParams(
                android.widget.FrameLayout.LayoutParams.WRAP_CONTENT,
                android.widget.FrameLayout.LayoutParams.WRAP_CONTENT))
        surfaceView.holder.addCallback(this)
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        if (audited) return
        audited = true
        Thread {
            val failures = nativeAudit(holder.surface)
            runOnUiThread {
                statusView.text = when {
                    failures == 0 -> "M5/M6 AUDIT: ALL PASS (${auditItemCount()} checks)"
                    else -> "M5/M6 AUDIT: $failures FAILURES — see logcat"
                }
            }
        }.start()
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int,
                                width: Int, height: Int) {
        /* the audit drives resize internally via
         * gfx_android_handle_surface_change */
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        /* the audit drives destroy/recreate internally */
    }

    private fun auditItemCount(): Int = 12

    private external fun nativeAudit(surface: android.view.Surface): Int

    companion object {
        init { System.loadLibrary("gfx_audit") }
    }
}
