package com.idroid.gfx;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.FrameLayout;
import android.widget.TextView;

/**
 * Runs the Milestone 5/6 graphics audit (gfx/android/gfx_device_audit.cpp)
 * against the real Android display stack: SurfaceView -> ANativeWindow ->
 * EGL -> GLES driver -> eglSwapBuffers, plus readback verification.
 *
 * Results land in logcat under the "gfx-device-audit" tag:
 *   AUDIT item=... result=PASS|FAIL
 *   AUDIT-VERDICT ALL-PASS | <N>-FAILURES
 *
 * It then forwards every Android touch event to the Milestone 8 input
 * bridge (gfx/touch.cpp) and, once input has been idle for a moment,
 * reports the touch items as "TOUCH-VERDICT ..." lines.
 *
 * Drive it from a host with:
 *   adb shell input swipe 100 200 600 1000 500   # began -> moved -> ended
 *   adb shell input tap 384 640                  # a tap
 */
public class GfxAuditActivity extends Activity implements SurfaceHolder.Callback {

    private static final int ACTION_DOWN = 0;
    private static final int ACTION_UP = 1;
    private static final int ACTION_MOVE = 2;
    private static final int ACTION_CANCEL = 3;

    private SurfaceView surfaceView;
    private TextView statusView;
    private boolean audited;
    private boolean touchOpen;
    private int touchEvents;
    private final Handler touchHandler = new Handler(Looper.getMainLooper());
    private final Runnable touchReport = new Runnable() {
        @Override public void run() { reportTouch(); }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        surfaceView = new SurfaceView(this);
        statusView = new TextView(this);
        statusView.setText("gfx audit: waiting for surface...");
        setContentView(surfaceView);
        addContentView(statusView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT));
        surfaceView.getHolder().addCallback(this);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        if (audited) return;
        audited = true;
        final SurfaceHolder h = holder;
        new Thread(new Runnable() {
            @Override public void run() {
                final int failures = nativeAudit(h.getSurface());
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        statusView.setText(failures == 0
                                ? "M5/M6 AUDIT: ALL PASS"
                                : "M5/M6 AUDIT: " + failures + " FAILURES (see logcat)");
                        statusView.append("\nnow swipe across the screen");
                    }
                });
            }
        }).start();
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width,
                               int height) {
        /* the audit drives resize internally via
         * gfx_android_handle_surface_change */
        if (!touchOpen && width > 0 && height > 0) {
            touchOpen = nativeTouchOpen(width, height) == 0;
        }
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        /* the audit drives destroy/recreate internally */
    }

    /** Sends one pointer of the current batch to the input bridge. */
    private void send(MotionEvent event, int action, int index) {
        nativeTouch(action, event.getPointerId(index), event.getX(index),
                event.getY(index), event.getPressure(index), event.getSize(index),
                event.getToolType(index), event.getEventTime() * 1000000L);
    }

    /** Flattens the Android MotionEvent batch into one sample per pointer,
     *  the shape gfx/touch.cpp consumes. */
    @Override
    public boolean onTouchEvent(MotionEvent event) {
        if (!touchOpen) return super.onTouchEvent(event);
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                send(event, ACTION_DOWN, 0);
                break;
            case MotionEvent.ACTION_UP:
                send(event, ACTION_UP, 0);
                break;
            case MotionEvent.ACTION_CANCEL:
                nativeTouch(ACTION_CANCEL, 0, 0f, 0f, 0f, 0f, 0,
                        event.getEventTime() * 1000000L);
                break;
            case MotionEvent.ACTION_POINTER_DOWN:
                send(event, ACTION_DOWN, event.getActionIndex());
                break;
            case MotionEvent.ACTION_POINTER_UP:
                send(event, ACTION_UP, event.getActionIndex());
                break;
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < event.getPointerCount(); i++)
                    send(event, ACTION_MOVE, i);
                break;
            default:
                break;
        }
        touchEvents++;
        touchHandler.removeCallbacks(touchReport);
        touchHandler.postDelayed(touchReport, 3000);
        return true;
    }

    private void reportTouch() {
        if (touchEvents == 0) return;
        int failures = nativeTouchReport();
        statusView.append("\nM8 TOUCH: " + (failures == 0 ? "ALL PASS"
                : failures + " FAILURES"));
    }

    private static native int nativeAudit(android.view.Surface surface);
    private static native int nativeTouchOpen(float width, float height);
    private static native int nativeTouch(int action, int pointerId, float x,
            float y, float pressure, float size, int tool, long timeNs);
    private static native int nativeTouchReport();

    static {
        System.loadLibrary("gfx_audit");
    }
}
