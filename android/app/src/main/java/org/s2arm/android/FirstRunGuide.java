// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import android.animation.ValueAnimator;
import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.text.Layout;
import android.text.SpannableStringBuilder;
import android.text.StaticLayout;
import android.text.TextPaint;
import android.text.TextUtils;
import android.text.style.StyleSpan;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.view.ViewOutlineProvider;
import android.view.WindowManager;
import android.view.animation.AccelerateDecelerateInterpolator;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * 首次进入游戏库的引导，照 iOS shell/Sources/S2ArmShellHost/S2ArmGuideView.swift 搭：三页横滑，① 设置在哪 ② 金手指在哪开 ③ 故障报修。
 * 每页上面示意图（Canvas 现画，不带图片资源，字跟 App 语言走）、下面文字：金色页眉小字、标题、几条带金点的说明（「**…**」加粗）。
 * 手机横屏（高度不到 520 dp）左图右文。底栏：页码点、第一页「跳过」其余「返回」、「下一步」，最后一页变「开始玩」。
 * 看过一次就不再弹（SharedPreferences guide / guide_seen_v1）：跳过、开始玩、返回键、手柄 B 都算看过。
 * 手柄（同 iOS guideInput）：左右翻页、A 下一页 / 最后一页完成、B 关。说明文字按安卓真实界面写：库页右上三颗圆钮、游戏内左上角齿轮与报修钮。
 */
final class FirstRunGuide {
    static final String PREFS = "guide", SEEN = "guide_seen_v1";
    static final int PAGES = 3;
    static final float COMPACT_BELOW_DP = 520;   // 同 iOS：高度不到 520 点左图右文

    static final int[] KICKERS = {R.string.guide_kicker_settings, R.string.guide_kicker_cheats, R.string.guide_kicker_report};
    static final int[] TITLES = {R.string.guide_title_settings, R.string.guide_title_cheats, R.string.guide_title_report};
    static final int[][] LINES = {
        {R.string.guide_settings_app, R.string.guide_settings_game, R.string.guide_settings_ingame},
        {R.string.guide_cheats_import, R.string.guide_cheats_ingame},
        {R.string.guide_report_where, R.string.guide_report_code, R.string.guide_report_ingame},
    };

    // iOS 的颜色：金 (0.96, 0.83, 0.55)、ShellPalette.cream / muted / surface、底色黑 72%
    private static final int GOLD = 0xFFF5D48C, GLOW = 0x99F5B84D, CREAM = 0xFFFFF0D6, MUTED = 0xFF91949C, SURFACE = 0xFF1A1A1C, DIM = 0xB8000000;

    private final Activity activity;
    private final Dialog dialog;
    private final float dp;
    private final Pager pager;
    private final View[] dots = new View[PAGES];
    private final LinearLayout dotRow;
    private final TextView back, next;
    private int page;

    static boolean seen(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(SEEN, false);
    }

    /** 游戏库第一次显示时调：看过就不弹（返回 null），没看过弹出并返回这个引导。 */
    static FirstRunGuide showIfFirst(Activity activity) {
        if (seen(activity)) return null;
        FirstRunGuide guide = new FirstRunGuide(activity);
        guide.dialog.show();
        return guide;
    }

    private FirstRunGuide(Activity activity) {
        this.activity = activity;
        dp = activity.getResources().getDisplayMetrics().density;
        android.graphics.Rect bounds = activity.getWindowManager().getCurrentWindowMetrics().getBounds();
        float widthDp = bounds.width() / dp, heightDp = bounds.height() / dp;
        boolean compact = heightDp < COMPACT_BELOW_DP;
        int width = px(Math.min(compact ? 760 : 720, widthDp - 32));
        int height = px(compact ? Math.min(heightDp - 24, 360) : Math.min(heightDp - 24, 240 + 180 + 61));

        LinearLayout card = new LinearLayout(activity);
        card.setOrientation(LinearLayout.VERTICAL);
        GradientDrawable surface = new GradientDrawable();
        surface.setColor(SURFACE); surface.setCornerRadius(22 * dp); surface.setStroke(Math.max(1, Math.round(dp)), 0x14FFFFFF);
        card.setBackground(surface);
        card.setOutlineProvider(ViewOutlineProvider.BACKGROUND);
        card.setClipToOutline(true);
        pager = new Pager(activity);
        for (int i = 0; i < PAGES; i++) pager.addView(pageView(i, compact, width), new FrameLayout.LayoutParams(-1, -1));
        card.addView(pager, new LinearLayout.LayoutParams(-1, 0, 1f));
        View rule = new View(activity); rule.setBackgroundColor(0x14FFFFFF);
        card.addView(rule, new LinearLayout.LayoutParams(-1, Math.max(1, Math.round(dp))));

        // 底栏：页码点 | 空 | 跳过 / 返回 | 下一步 / 开始玩
        LinearLayout footer = new LinearLayout(activity);
        footer.setGravity(Gravity.CENTER_VERTICAL);
        footer.setPadding(px(20), 0, px(20), 0);
        dotRow = new LinearLayout(activity);
        dotRow.setGravity(Gravity.CENTER_VERTICAL);
        for (int i = 0; i < PAGES; i++) {
            final int target = i;
            FrameLayout hit = new FrameLayout(activity);   // 点本身 8 dp，点按范围四周各放 8 dp（同 iOS inset -8）
            hit.setPadding(i == 0 ? 0 : px(3.5f), px(8), px(3.5f), px(8));
            View dot = new View(activity);
            hit.addView(dot, new FrameLayout.LayoutParams(px(8), px(8)));
            hit.setOnClickListener(v -> go(target));
            dots[i] = dot;
            dotRow.addView(hit);
        }
        footer.addView(dotRow);
        footer.addView(new View(activity), new LinearLayout.LayoutParams(0, 1, 1f));
        back = new TextView(activity);
        back.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15); back.setTypeface(Typeface.DEFAULT_BOLD); back.setTextColor(MUTED);
        back.setPadding(px(8), px(8), px(8), px(8));
        back.setOnClickListener(v -> { if (page == 0) close(); else go(page - 1); });
        footer.addView(back);
        next = new TextView(activity);
        next.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15.5f); next.setTypeface(Typeface.DEFAULT_BOLD); next.setTextColor(0xFF000000);
        next.setGravity(Gravity.CENTER); next.setPadding(px(22), 0, px(22), 0);
        GradientDrawable pill = new GradientDrawable(); pill.setColor(CREAM); pill.setCornerRadius(20 * dp);
        next.setBackground(pill);
        next.setOnClickListener(v -> { if (page >= PAGES - 1) close(); else go(page + 1); });
        LinearLayout.LayoutParams nextAt = new LinearLayout.LayoutParams(-2, px(40)); nextAt.leftMargin = px(12);
        footer.addView(next, nextAt);
        card.addView(footer, new LinearLayout.LayoutParams(-1, px(60)));

        FrameLayout root = new FrameLayout(activity);
        root.setBackgroundColor(DIM);
        root.addView(card, new FrameLayout.LayoutParams(width, height, Gravity.CENTER));

        dialog = new Dialog(activity, android.R.style.Theme_Material_NoActionBar_Fullscreen);
        dialog.setContentView(root);
        if (dialog.getWindow() != null) {
            dialog.getWindow().setBackgroundDrawable(new ColorDrawable(0));
            dialog.getWindow().getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        }
        dialog.setCanceledOnTouchOutside(false);
        dialog.setCancelable(true);                    // 返回键关引导
        dialog.setOnCancelListener(d -> markSeen());   // 返回键关也算看过
        dialog.setOnKeyListener((d, keyCode, event) -> key(keyCode, event));
        go(0);
    }

    /** 手柄（同 iOS guideInput）：左右翻页、A 下一页 / 最后一页完成、B 关。按下时动作，抬起也吃掉。 */
    private boolean key(int keyCode, KeyEvent event) {
        boolean down = event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0;
        switch (keyCode) {
            case KeyEvent.KEYCODE_DPAD_RIGHT: if (down) go(Math.min(page + 1, PAGES - 1)); return true;
            case KeyEvent.KEYCODE_DPAD_LEFT: if (down) go(Math.max(page - 1, 0)); return true;
            case KeyEvent.KEYCODE_BUTTON_A: if (down) { if (page >= PAGES - 1) close(); else go(page + 1); } return true;
            case KeyEvent.KEYCODE_BUTTON_B: if (down) close(); return true;
            default: return false;
        }
    }

    /** 关掉（跳过、开始玩、手柄 B）：记看过。 */
    void close() {
        markSeen();
        dialog.dismiss();
    }

    /** 库页销毁时收起窗口：不算看过，下次进库页照常弹。 */
    void dismiss() {
        if (dialog.isShowing()) dialog.dismiss();
    }

    private void markSeen() {
        activity.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean(SEEN, true).apply();
        Log.i("S2Arm", "Library: first-run guide seen (closed on page " + (page + 1) + ")");
    }

    private void go(int target) {
        page = target;
        pager.scrollTo(target);
        for (int i = 0; i < PAGES; i++) {
            GradientDrawable d = new GradientDrawable(); d.setCornerRadius(4 * dp); d.setColor(i == page ? CREAM : 0x33FFFFFF);
            dots[i].setBackground(d);
            ViewGroup.LayoutParams lp = dots[i].getLayoutParams();
            lp.width = px(i == page ? 22 : 8);
            dots[i].setLayoutParams(lp);
        }
        dotRow.setContentDescription((page + 1) + " / " + PAGES);
        back.setText(page == 0 ? R.string.guide_skip : R.string.guide_back);
        next.setText(page >= PAGES - 1 ? R.string.guide_start : R.string.guide_next);
    }

    private int px(float dps) { return Math.round(dps * dp); }

    // ---- 每页 ----

    private View pageView(int i, boolean compact, int width) {
        LinearLayout box = new LinearLayout(activity);
        box.setOrientation(compact ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        Art art = new Art(activity, i);
        ScrollView scroll = new ScrollView(activity);   // 放得下就不滚；大字号 / 小屏放不下才滚
        scroll.setFillViewport(true);
        scroll.setOverScrollMode(View.OVER_SCROLL_IF_CONTENT_SCROLLS);
        scroll.addView(words(i, compact));
        if (compact) {
            box.addView(art, new LinearLayout.LayoutParams(Math.round(width * 0.46f), -1));
            box.addView(scroll, new LinearLayout.LayoutParams(0, -1, 1f));
        } else {
            box.addView(art, new LinearLayout.LayoutParams(-1, px(240)));
            box.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1f));
        }
        return box;
    }

    private View words(int i, boolean compact) {
        LinearLayout col = new LinearLayout(activity);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(compact ? Gravity.CENTER_VERTICAL : Gravity.TOP);
        col.setPadding(px(20), px(14), px(20), px(14));
        TextView kicker = text(12, true, GOLD);
        kicker.setLetterSpacing(1f / 12);   // tracking 1 点
        kicker.setText(KICKERS[i]);
        col.addView(kicker);
        TextView title = text(21, true, 0xFFFFFFFF);
        title.setText(TITLES[i]);
        col.addView(title, spaced());
        for (int line : LINES[i]) {
            LinearLayout row = new LinearLayout(activity);
            View dot = new View(activity);
            GradientDrawable round = new GradientDrawable(); round.setShape(GradientDrawable.OVAL); round.setColor(GOLD);
            dot.setBackground(round);
            LinearLayout.LayoutParams dotAt = new LinearLayout.LayoutParams(px(5), px(5));
            dotAt.topMargin = px(7); dotAt.rightMargin = px(8);
            row.addView(dot, dotAt);
            TextView t = text(14, false, 0xFFDBDBDB);
            t.setText(rich(activity.getString(line)));
            row.addView(t, new LinearLayout.LayoutParams(0, -2, 1f));
            col.addView(row, spaced());
        }
        return col;
    }

    private LinearLayout.LayoutParams spaced() {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2);
        lp.topMargin = px(8);
        return lp;
    }

    private TextView text(float sp, boolean bold, int color) {
        TextView t = new TextView(activity);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTypeface(Typeface.create(Typeface.DEFAULT, bold ? Typeface.BOLD : Typeface.NORMAL));
        t.setTextColor(color);
        return t;
    }

    /** 「**…**」加粗（同 iOS 用 Markdown 的那一种），记号本身去掉。 */
    static CharSequence rich(String s) {
        SpannableStringBuilder out = new SpannableStringBuilder();
        int at = 0;
        while (true) {
            int open = s.indexOf("**", at), shut = open < 0 ? -1 : s.indexOf("**", open + 2);
            if (shut < 0) { out.append(s.substring(at)); return out; }
            out.append(s, at, open);
            int start = out.length();
            out.append(s, open + 2, shut);
            out.setSpan(new StyleSpan(Typeface.BOLD), start, out.length(), SpannableStringBuilder.SPAN_EXCLUSIVE_EXCLUSIVE);
            at = shut + 2;
        }
    }

    // ---- 横滑翻页（同 iOS TabView .page：手指左右滑） ----

    private final class Pager extends FrameLayout {
        private final int slop;
        private float offset, downX, downY, downOffset;
        private boolean dragging;
        private VelocityTracker velocity;
        private ValueAnimator settle;

        Pager(Context c) {
            super(c);
            slop = ViewConfiguration.get(c).getScaledTouchSlop();
            setClipChildren(true);
        }

        void scrollTo(int target) {
            if (settle != null) settle.cancel();
            if (getWidth() == 0) { offset = target; place(); return; }
            settle = ValueAnimator.ofFloat(offset, target).setDuration(250);
            settle.setInterpolator(new AccelerateDecelerateInterpolator());
            settle.addUpdateListener(a -> { offset = (float) a.getAnimatedValue(); place(); });
            settle.start();
        }

        private void place() {
            for (int i = 0; i < getChildCount(); i++) getChildAt(i).setTranslationX((i - offset) * getWidth());
        }

        @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
            super.onLayout(changed, l, t, r, b);
            place();
        }

        @Override public boolean onInterceptTouchEvent(MotionEvent e) {
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN) {
                downX = e.getX(); downY = e.getY(); downOffset = offset; dragging = false;
                if (settle != null && settle.isRunning()) { settle.cancel(); downOffset = offset; dragging = true; }
            } else if (e.getActionMasked() == MotionEvent.ACTION_MOVE && !dragging) {
                float dx = Math.abs(e.getX() - downX), dy = Math.abs(e.getY() - downY);
                if (dx > slop && dx > dy) { dragging = true; downX = e.getX(); downOffset = offset; }
            }
            if (dragging) track(e);
            return dragging;
        }

        @Override public boolean onTouchEvent(MotionEvent e) {
            track(e);
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN: return true;
                case MotionEvent.ACTION_MOVE:
                    if (!dragging && Math.abs(e.getX() - downX) > slop) { dragging = true; downX = e.getX(); downOffset = offset; }
                    if (dragging) {
                        offset = Math.max(-0.15f, Math.min(PAGES - 1 + 0.15f, downOffset - (e.getX() - downX) / Math.max(1, getWidth())));
                        place();
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    float vx = 0;
                    if (velocity != null) { velocity.computeCurrentVelocity(1000); vx = velocity.getXVelocity(); velocity.recycle(); velocity = null; }
                    int target = Math.round(offset);
                    if (dragging && Math.abs(vx) > 600 * dp) target = vx < 0 ? (int) Math.floor(offset) + 1 : (int) Math.ceil(offset) - 1;
                    dragging = false;
                    go(Math.max(0, Math.min(PAGES - 1, target)));
                    return true;
                default: return true;
            }
        }

        private void track(MotionEvent e) {
            if (velocity == null) velocity = VelocityTracker.obtain();
            velocity.addMovement(e);
        }
    }

    // ---- 示意图（Canvas 现画，不是截图）：按设计尺寸 300×146 画在横屏手机框里，再整体缩放到可用区域 ----

    private final class Art extends View {
        private static final float W = 300, H = 146;
        private final int kind;
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final TextPaint tp = new TextPaint(Paint.ANTI_ALIAS_FLAG);
        private final RectF r = new RectF();

        Art(Context c, int kind) {
            super(c);
            this.kind = kind;
            p.setStrokeCap(Paint.Cap.ROUND); p.setStrokeJoin(Paint.Join.ROUND);
        }

        @Override protected void onDraw(Canvas k) {
            float w = getWidth(), h = getHeight();
            p.setStyle(Paint.Style.FILL);
            p.setShader(new LinearGradient(0, 0, w, h, 0xFF291F1A, 0xFF12171F, Shader.TileMode.CLAMP));
            k.drawRect(0, 0, w, h, p);
            p.setShader(null);
            float scale = Math.max(0.1f, Math.min((w - 24 * dp) / (W + 12), (h - 24 * dp) / (H + 12)));
            k.save();
            k.translate((w - (W + 12) * scale) / 2, (h - (H + 12) * scale) / 2);
            k.scale(scale, scale);
            r.set(0, 0, W + 12, H + 12);
            p.setColor(0xFF000000); k.drawRoundRect(r, 19, 19, p);
            p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(1.5f); p.setColor(0x38FFFFFF); k.drawRoundRect(r, 19, 19, p);
            Path screen = new Path(); screen.addRoundRect(6, 6, 6 + W, 6 + H, 14, 14, Path.Direction.CW);
            k.clipPath(screen);
            k.translate(6, 6);
            if (kind == 0) library(k); else if (kind == 1) inGame(k); else report(k);
            k.restore();
        }

        /** 第 1 页：游戏库——右上三颗圆钮（调节 / 手柄 / 齿轮），调节和齿轮圈出来；正中一张选中的封面（同 LibraryShelf）。 */
        private void library(Canvas k) {
            fill(k, 0xFF0E0E0F);
            label(k, activity.getString(R.string.library_your_games), 12, 21, 110, 7.5f, 0xD9FFFFFF, true);
            float y = 9, gx = W - 10 - 22, px2 = gx - 5 - 30, sx = px2 - 5 - 22;
            chip(k, sx, y, 22, 0); chip(k, px2, y, 30, 1); chip(k, gx, y, 22, 2);
            ring(k, sx, y, sx + 22, y + 17, 8.5f); ring(k, gx, y, gx + 22, y + 17, 8.5f);
            card(k, 18, 53, 64, 36, false); card(k, 218, 53, 64, 36, false); card(k, 94, 40, 112, 63, true);
            p.setStyle(Paint.Style.FILL); p.setColor(0x80FFFFFF);
            r.set(120, 111, 180, 116); k.drawRoundRect(r, 2.5f, 2.5f, p);
        }

        /** 第 2 页：游戏里——左上角齿轮（圈出）和右边的报修钮；齿轮开的游戏内菜单里「金手指」→ 金手指面板逐条开关。 */
        private void inGame(Canvas k) {
            scene(k);
            button(k, 9, 8, true); button(k, 33, 8, false);
            ring(k, 9, 8, 29, 28, 10);
            panel(k, 9, 34, 124, 4 * 18 + 4, 0xF5292929, false);
            label(k, activity.getString(R.string.touch_menu_title), 17, 47, 108, 8.5f, 0xFFFFFFFF, true);
            label(k, activity.getString(R.string.touch_menu_edit_positions), 17, 65, 108, 8.5f, 0xFFFFFFFF, false);
            label(k, activity.getString(R.string.touch_appearance_opacity), 17, 83, 108, 8.5f, 0xFFFFFFFF, false);
            label(k, activity.getString(R.string.cheats_title), 17, 101, 108, 8.5f, GOLD, true);
            panel(k, 142, 62, 148, 62, 0xF8333333, true);
            label(k, activity.getString(R.string.cheats_title), 150, 76, 132, 8.5f, 0xFFFFFFFF, true);
            for (int i = 0; i < 2; i++) {
                float ry = 86 + i * 17;
                p.setStyle(Paint.Style.FILL); p.setColor(0x40FFFFFF);
                r.set(150, ry + 4, 230, ry + 8); k.drawRoundRect(r, 2, 2, p);
                toggle(k, 262, ry + 1, i == 0);
            }
        }

        /** 第 3 页：App 设置最下面的「故障报修…」（圈出）→ 拿到的短码。 */
        private void report(Canvas k) {
            fill(k, 0xFF1A1A1C);
            label(k, activity.getString(R.string.settings_app_section), 12, 20, 150, 9, 0xFFFFFFFF, true);
            int[] rows = {R.string.import_games, R.string.scaling_filter, R.string.ldn_settings};
            for (int i = 0; i < rows.length; i++) row(k, 12, 28 + i * 23, activity.getString(rows[i]), false);
            row(k, 12, 99, activity.getString(R.string.report_problem), true);
            p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(2); p.setColor(GOLD);
            k.drawLine(170, 111, 184, 111, p); k.drawLine(179, 106, 184, 111, p); k.drawLine(179, 116, 184, 111, p);
            p.setStyle(Paint.Style.FILL); p.setColor(0x12FFFFFF);
            r.set(192, 72, 288, 136); k.drawRoundRect(r, 8, 8, p);
            tp.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD)); tp.setTextSize(17); tp.setColor(0xFFFFFFFF);
            k.drawText("D-96EB", 200, 96, tp);
            tp.setTypeface(Typeface.DEFAULT); tp.setTextSize(7.5f); tp.setColor(MUTED);
            StaticLayout hint = StaticLayout.Builder.obtain(activity.getString(R.string.guide_art_code_hint), 0,
                    activity.getString(R.string.guide_art_code_hint).length(), tp, 80)
                .setAlignment(Layout.Alignment.ALIGN_NORMAL).setMaxLines(4).setEllipsize(TextUtils.TruncateAt.END).build();
            k.save(); k.translate(200, 102); hint.draw(k); k.restore();
        }

        // ---- 零件 ----

        private void fill(Canvas k, int color) { p.setStyle(Paint.Style.FILL); p.setColor(color); k.drawRect(0, 0, W, H, p); }

        /** 一行字：放不下先缩到 70%，再放不下截断加省略号。 */
        private void label(Canvas k, String s, float x, float baseline, float max, float size, int color, boolean bold) {
            tp.setTypeface(Typeface.create(Typeface.DEFAULT, bold ? Typeface.BOLD : Typeface.NORMAL));
            tp.setTextSize(size); tp.setColor(color);
            if (tp.measureText(s) > max) tp.setTextSize(Math.max(size * 0.7f, size * max / tp.measureText(s)));
            k.drawText(TextUtils.ellipsize(s, tp, max, TextUtils.TruncateAt.END).toString(), x, baseline, tp);
        }

        /** 金色圈：指出要点哪里（同 iOS Ring：描边 1.8，外扩 3，金色光晕）。 */
        private void ring(Canvas k, float l, float t, float rr, float b, float radius) {
            p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(1.8f); p.setColor(GOLD);
            p.setShadowLayer(5, 0, 0, GLOW);
            r.set(l - 3, t - 3, rr + 3, b + 3); k.drawRoundRect(r, radius + 3, radius + 3, p);
            p.clearShadowLayer();
        }

        /** 库页圆钮：黑 50% 底 + 14% 白描边（同 LibraryShelf.chip），0 调节 / 1 手柄带数字 / 2 齿轮。 */
        private void chip(Canvas k, float x, float y, float w, int glyph) {
            r.set(x, y, x + w, y + 17);
            p.setStyle(Paint.Style.FILL); p.setColor(0x80000000); k.drawRoundRect(r, 8.5f, 8.5f, p);
            p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(0.6f); p.setColor(0x24FFFFFF); k.drawRoundRect(r, 8.5f, 8.5f, p);
            float cx = glyph == 1 ? x + 10 : x + w / 2, cy = y + 8.5f, s = 9;
            p.setColor(0xFFFFFFFF); p.setStrokeWidth(0.9f);
            if (glyph == 0) {
                float[] ys = {-0.28f, 0, 0.28f}, knobs = {0.15f, -0.18f, 0.05f};
                for (int i = 0; i < 3; i++) {
                    k.drawLine(cx - s * 0.42f, cy + ys[i] * s, cx + s * 0.42f, cy + ys[i] * s, p);
                    p.setStyle(Paint.Style.FILL); p.setColor(0xFF000000); k.drawCircle(cx + knobs[i] * s, cy + ys[i] * s, s * 0.12f, p);
                    p.setStyle(Paint.Style.STROKE); p.setColor(0xFFFFFFFF); k.drawCircle(cx + knobs[i] * s, cy + ys[i] * s, s * 0.12f, p);
                }
            } else if (glyph == 1) {
                r.set(cx - s * 0.46f, cy - s * 0.26f, cx + s * 0.46f, cy + s * 0.3f); k.drawRoundRect(r, s * 0.28f, s * 0.28f, p);
                label(k, "1", x + 19, y + 11.5f, 8, 7.5f, 0xFFFFFFFF, true);
            } else {
                gear(k, cx, cy, s);
            }
        }

        private void gear(Canvas k, float cx, float cy, float s) {
            p.setStyle(Paint.Style.STROKE); p.setColor(0xFFFFFFFF); p.setStrokeWidth(0.9f);
            float rad = s * 0.3f;
            k.drawCircle(cx, cy, rad, p); k.drawCircle(cx, cy, s * 0.11f, p);
            p.setStrokeWidth(1.6f);
            for (int i = 0; i < 8; i++) {
                double a = Math.PI / 4 * i;
                k.drawLine(cx + (float) Math.cos(a) * rad, cy + (float) Math.sin(a) * rad, cx + (float) Math.cos(a) * s * 0.44f, cy + (float) Math.sin(a) * s * 0.44f, p);
            }
            p.setStrokeWidth(0.9f);
        }

        /** 库页封面卡片：正中那张亮、描米色边，两侧暗。 */
        private void card(Canvas k, float x, float y, float w, float h, boolean selected) {
            r.set(x, y, x + w, y + h);
            p.setStyle(Paint.Style.FILL);
            p.setShader(new LinearGradient(0, y, 0, y + h, selected ? 0xFFF2994D : 0xFF3D3D3D, selected ? 0xFF5C3D73 : 0xFF292929, Shader.TileMode.CLAMP));
            k.drawRoundRect(r, 7, 7, p);
            p.setShader(null);
            if (selected) { p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(1.5f); p.setColor(CREAM); k.drawRoundRect(r, 7, 7, p); }
        }

        /** 游戏画面的示意：晚霞、太阳、山（同 iOS Scene）。 */
        private void scene(Canvas k) {
            p.setStyle(Paint.Style.FILL);
            p.setShader(new LinearGradient(0, 0, 0, H, new int[]{0xFFF2A359, 0xFFE37059, 0xFF5C3D73}, null, Shader.TileMode.CLAMP));
            k.drawRect(0, 0, W, H, p);
            p.setShader(null);
            p.setColor(0xFFFFE3A6); k.drawCircle(W * 0.66f, H * 0.36f, H * 0.18f, p);
            Path hills = new Path();
            hills.moveTo(0, H * 0.72f); hills.lineTo(W * 0.18f, H * 0.48f); hills.lineTo(W * 0.36f, H * 0.66f);
            hills.lineTo(W * 0.55f, H * 0.40f); hills.lineTo(W * 0.76f, H * 0.62f); hills.lineTo(W, H * 0.50f);
            hills.lineTo(W, H); hills.lineTo(0, H); hills.close();
            p.setColor(0xFF3B2954); k.drawPath(hills, p);
        }

        /** 游戏内左上角的钮（同 InGameButtons：黑 45% 圆底，白色线条图标）：齿轮或报修气泡。 */
        private void button(Canvas k, float x, float y, boolean isGear) {
            p.setStyle(Paint.Style.FILL); p.setColor(0x73000000); k.drawCircle(x + 10, y + 10, 10, p);
            float cx = x + 10, cy = y + 10, s = 11;
            if (isGear) { gear(k, cx, cy, s); return; }
            p.setStyle(Paint.Style.STROKE); p.setColor(0xFFFFFFFF); p.setStrokeWidth(0.9f);
            float l = cx - s * 0.45f, t = cy - s * 0.4f, rr = cx + s * 0.45f, b = cy + s * 0.22f;
            r.set(l, t, rr, b); k.drawRoundRect(r, s * 0.16f, s * 0.16f, p);
            k.drawLine(l + s * 0.2f, b, l + s * 0.12f, cy + s * 0.42f, p);
            k.drawLine(l + s * 0.12f, cy + s * 0.42f, l + s * 0.42f, b, p);
            k.drawLine(cx, t + s * 0.13f, cx, b - s * 0.24f, p);
        }

        private void panel(Canvas k, float x, float y, float w, float h, int color, boolean goldEdge) {
            r.set(x, y, x + w, y + h);
            p.setStyle(Paint.Style.FILL); p.setColor(color); k.drawRoundRect(r, 8, 8, p);
            if (goldEdge) { p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(1.5f); p.setColor(GOLD); k.drawRoundRect(r, 8, 8, p); }
        }

        private void toggle(Canvas k, float x, float y, boolean on) {
            r.set(x, y, x + 20, y + 11);
            p.setStyle(Paint.Style.FILL); p.setColor(on ? 0xFF43A047 : 0x40FFFFFF); k.drawRoundRect(r, 5.5f, 5.5f, p);
            p.setColor(0xFFFFFFFF); k.drawCircle(on ? x + 14.5f : x + 5.5f, y + 5.5f, 4.2f, p);
        }

        /** App 设置里的一颗按钮（一行字），要点的那颗圈出来。 */
        private void row(Canvas k, float x, float y, String s, boolean ringed) {
            r.set(x, y, x + 150, y + 18);
            p.setStyle(Paint.Style.FILL); p.setColor(0x12FFFFFF); k.drawRoundRect(r, 5, 5, p);
            label(k, s, x + 7, y + 12, 136, 8, ringed ? 0xFFFFFFFF : 0xB3FFFFFF, ringed);
            if (ringed) ring(k, x, y, x + 150, y + 18, 5);
        }
    }
}
