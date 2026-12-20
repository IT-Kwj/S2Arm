// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.view.InputDevice;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.util.List;

/**
 * 游戏内「分配玩家」（#3180，口径同 iOS ios/player_assign.m）：从 P1 起依次在每位玩家的手柄上按任意键登记，
 * 「好」写顺序表并立即生效，「取消」不写，「重新开始」清空本次登记，「恢复自动」删表回到按连接顺序。
 * 输入由 MainActivity 的 dispatchKeyEvent / onGenericMotionEvent 转进来，登记结果交给 Host 保存和应用。
 */
final class PlayerAssignDialog {
    interface Host {
        List<InputDevice> gamepads();
        boolean save(PadOrder order);
    }

    private final Activity activity;
    private final Host host;
    private final GamepadState motion = new GamepadState();
    private final PadOrder order = new PadOrder();
    private final TextView[] rows = new TextView[PadOrder.MAX];
    private final TextView[] extra = new TextView[2];
    private AlertDialog dialog;
    private Runnable closed;

    PlayerAssignDialog(Activity activity, Host host) {
        this.activity = activity;
        this.host = host;
    }

    /** Stable identity of a controller across reconnects: Android's unique descriptor, name fallback for odd devices. */
    static String keyOf(InputDevice device) {
        String descriptor = device.getDescriptor();
        if (descriptor != null && !descriptor.isEmpty()) return descriptor;
        return "name:" + device.getVendorId() + ":" + device.getProductId() + ":" + device.getName();
    }

    static String labelOf(InputDevice device, List<InputDevice> connected) {
        String name = device.getName();
        if (name == null || name.isEmpty()) name = "Controller";
        int index = 0, total = 0;
        for (InputDevice other : connected) {
            if (name.equals(other.getName())) total++;
            if (other.getId() == device.getId()) index = total - 1;
        }
        return total > 1 ? name + " (" + (index + 1) + ")" : name;
    }

    void setOnClosed(Runnable closed) { this.closed = closed; }

    void show() {
        LinearLayout content = new LinearLayout(activity);
        content.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * activity.getResources().getDisplayMetrics().density);
        content.setPadding(pad, pad / 2, pad, pad / 2);
        TextView hint = new TextView(activity);
        hint.setText(R.string.assign_hint);
        hint.setPadding(0, 0, 0, pad / 2);
        for (int i = 0; i < PadOrder.MAX; i++) {
            rows[i] = new TextView(activity);
            rows[i].setTextSize(18);
            rows[i].setPadding(0, pad / 3, 0, pad / 3);
            content.addView(rows[i]);
        }
        content.addView(hint);
        int accent = 0xFF42A5F5;
        for (int j = 0; j < 2; j++) {
            extra[j] = new TextView(activity);
            extra[j].setTextColor(accent);
            extra[j].setPadding(0, pad / 2, 0, pad / 2);
            extra[j].setGravity(Gravity.START);
            final int which = j;
            extra[j].setOnClickListener(v -> choose(which));
            content.addView(extra[j]);
        }
        extra[0].setText(R.string.assign_restart);
        extra[1].setText(R.string.assign_automatic);

        AlertDialog built = new PadDialog(activity);
        built.setTitle(R.string.assign_title);
        built.setView(content);
        built.setButton(AlertDialog.BUTTON_POSITIVE, activity.getString(R.string.assign_ok), (android.content.DialogInterface.OnClickListener) null);
        built.setButton(AlertDialog.BUTTON_NEGATIVE, activity.getString(android.R.string.cancel), (android.content.DialogInterface.OnClickListener) null);
        dialog = built;
        dialog.setOnShowListener(d -> dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> saveAndClose()));
        dialog.setOnDismissListener(d -> {
            dialog = null;
            Runnable cb = closed;
            closed = null;
            if (cb != null) cb.run();
        });
        dialog.show();
        updateRows();
    }

    boolean isShowing() { return dialog != null && dialog.isShowing(); }

    /** A physical controller button / deliberate stick movement while the panel is open. */
    void onPadInput(InputDevice device) {
        if (!isShowing() || device == null || !PadFeedback.isGamepad(device)) return;
        String key = keyOf(device);
        if (order.contains(key)) return;
        if (order.add(key, labelOf(device, host.gamepads()))) updateRows();
    }

    private void saveAndClose() {
        if (dialog == null) return;
        if (!order.active()) { dialog.dismiss(); return; }   // 一位都没登记：不写，照旧（同 iOS）
        if (host.save(order)) dialog.dismiss();
        else Toast.makeText(activity, R.string.assign_save_failed, Toast.LENGTH_LONG).show();
    }

    private void choose(int which) {
        if (which == 0) {
            order.clear();
            updateRows();
            return;
        }
        if (host.save(new PadOrder()) && dialog != null) dialog.dismiss();
    }

    /** 对话框自己收手柄键 / 摇杆：主窗口的 dispatchKeyEvent 在模态对话框打开时收不到。 */
    private final class PadDialog extends AlertDialog {
        PadDialog(Activity context) { super(context); }
        private boolean isController(int source) {
            return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        }
        @Override public boolean dispatchKeyEvent(KeyEvent event) {
            if (isController(event.getSource())) {
                if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) onPadInput(event.getDevice());
                return true;   // 手柄按键只用于登记本次分配，不拿它去点对话框按钮（否则按一下就把面板关了）
            }
            return super.dispatchKeyEvent(event);
        }
        @Override public boolean onGenericMotionEvent(MotionEvent event) {
            if (isController(event.getSource())) {
                if (event.getAction() == MotionEvent.ACTION_MOVE) {
                    motion.motion(event.getAxisValue(MotionEvent.AXIS_X), event.getAxisValue(MotionEvent.AXIS_Y),
                        event.getAxisValue(MotionEvent.AXIS_Z), event.getAxisValue(MotionEvent.AXIS_RZ),
                        event.getAxisValue(MotionEvent.AXIS_HAT_X), event.getAxisValue(MotionEvent.AXIS_HAT_Y),
                        event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_RTRIGGER), 0.15f);
                    if (motion.deliberate()) onPadInput(event.getDevice());
                }
                return true;
            }
            return super.onGenericMotionEvent(event);
        }
    }

    private void updateRows() {
        for (int i = 0; i < PadOrder.MAX; i++) {
            String text = "P" + (i + 1) + "   " + (i < order.count() ? order.entry(i).label
                : i == order.count() ? activity.getString(R.string.assign_waiting) : "");
            rows[i].setText(text);
        }
    }
}
