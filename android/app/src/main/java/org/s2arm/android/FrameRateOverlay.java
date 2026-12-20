package org.s2arm.android;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.widget.TextView;

/**
 * One lightweight UI refresh per second, independent of the diagnostic panel.
 * 一行「NN 帧 · X.X GB」（#528 第 15 项第二片，写法同 iOS / Mac 简版性能浮层，PerfBrief）：帧数每秒算一次，
 * 内存是 PssSampler 后台每 5 秒读的匿名常驻量和客体背板分配量之和，取最近一次的值；浮层关着或游戏在后台时不读。
 * 第二行「电池 36.5℃ · 发热 正常」（#2993）：电池温度取系统电池广播的粘性值，发热档取 PowerManager 热状态，随帧数每秒读一次。
 */
final class FrameRateOverlay extends TextView {
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final FrameRateSample sample = new FrameRateSample();
    private final PssSampler memory = PssSampler.forSelf(NativeBridge::guestBackingBytes);
    private final String format, fpsFormat, thermalFormat;
    private final String[] thermalLevels;
    private final android.os.PowerManager power;
    private boolean resumed, enabled;
    private final Runnable tick = new Runnable() {
        @Override public void run() {
            if (!resumed || !enabled) return;
            double fps = sample.sample(NativeBridge.gamePresentCount(), SystemClock.elapsedRealtimeNanos());
            String t = text(fps);
            setText(t);
            setVisibility(t.isEmpty() ? GONE : VISIBLE);
            handler.postDelayed(this, 1000);
        }
    };

    FrameRateOverlay(Context context) {
        super(context);
        format = context.getString(R.string.fps_overlay_brief);
        fpsFormat = context.getString(R.string.fps_overlay_fps);
        thermalFormat = context.getString(R.string.fps_overlay_thermal);
        thermalLevels = context.getResources().getStringArray(R.array.thermal_levels);
        power = context.getSystemService(android.os.PowerManager.class);
        setTextColor(0xFFFFFFFF);
        setTextSize(14);
        setTypeface(android.graphics.Typeface.MONOSPACE);
        setBackgroundColor(0xB0000000);
        int pad = Math.round(6 * getResources().getDisplayMetrics().density);
        setPadding(pad * 2, pad, pad * 2, pad);
        setClickable(false);
        setFocusable(false);
        setContentDescription(context.getString(R.string.fps_overlay_description));
        setVisibility(GONE);
    }

    void setEnabledForGame(boolean value) {
        enabled = value;
        setVisibility(value ? VISIBLE : GONE);
        refresh();
    }

    void setResumed(boolean value) { resumed = value; refresh(); }

    /** 偏好 display/fps_pos 对应的停靠方位（PerfBrief.position）。 */
    static int gravity(int pos) {
        switch (PerfBrief.position(pos)) {
            case PerfBrief.POS_TOP_START: return android.view.Gravity.TOP | android.view.Gravity.START;
            case PerfBrief.POS_TOP_END: return android.view.Gravity.TOP | android.view.Gravity.END;
            case PerfBrief.POS_BOTTOM_START: return android.view.Gravity.BOTTOM | android.view.Gravity.START;
            case PerfBrief.POS_BOTTOM_END: return android.view.Gravity.BOTTOM | android.view.Gravity.END;
            default: return android.view.Gravity.TOP | android.view.Gravity.CENTER_HORIZONTAL;
        }
    }

    private boolean item(String key) {
        return getContext().getSharedPreferences("display", Context.MODE_PRIVATE).getBoolean(key, true);
    }

    private boolean anyItem() { return item(PerfBrief.PREF_FPS) || item(PerfBrief.PREF_MEMORY) || item(PerfBrief.PREF_TEMPERATURE); }

    private String text(double fps) {
        boolean showFps = item(PerfBrief.PREF_FPS), showMemory = item(PerfBrief.PREF_MEMORY), showTemperature = item(PerfBrief.PREF_TEMPERATURE);
        return PerfBrief.overlayText(format, fpsFormat, thermalFormat, thermalLevels, fps,
            showMemory ? memory.latestKb() : -1,
            showTemperature ? batteryTenths() : PerfBrief.TEMP_NONE,
            showTemperature ? thermalStatus() : -1,
            showFps, showMemory, showTemperature);
    }

    /** 电池温度（粘性广播，registerReceiver(null, …) 只取当前值、不登记接收器）。 */
    private int batteryTenths() {
        try {
            android.content.Intent battery = getContext().registerReceiver(null,
                new android.content.IntentFilter(android.content.Intent.ACTION_BATTERY_CHANGED));
            if (battery != null && battery.hasExtra(android.os.BatteryManager.EXTRA_TEMPERATURE))
                return battery.getIntExtra(android.os.BatteryManager.EXTRA_TEMPERATURE, PerfBrief.TEMP_NONE);
        } catch (RuntimeException ignored) { }
        return PerfBrief.TEMP_NONE;
    }

    private int thermalStatus() {
        try {
            if (power != null) return power.getCurrentThermalStatus();
        } catch (RuntimeException ignored) { }
        return -1;
    }

    private void refresh() {
        handler.removeCallbacks(tick);
        sample.reset();
        String t = text(Double.NaN);
        setText(t);
        boolean show = enabled && !t.isEmpty();
        setVisibility(show ? VISIBLE : GONE);
        if (enabled && resumed && anyItem()) {
            if (item(PerfBrief.PREF_MEMORY)) memory.start();
            handler.post(tick);
        } else memory.stop();
    }
}
