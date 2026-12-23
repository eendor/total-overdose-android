package org.totaloverdose.recomp;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.os.Build;
import android.os.SystemClock;
import android.view.DisplayCutout;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;

import java.util.ArrayList;
import java.util.List;

/**
 * Touch controls for whatever the game is doing right now.
 *
 * The native side reports the active scene and which input actions the game is
 * reading (tod_hud.c). Each scene has its own layout, and a button only shows
 * while the game reads its action, so "enter vehicle" or "reload" never appear
 * where they would do nothing.
 */
final class HudView extends View {
    private static final int LEFT = 0, RIGHT = 1;
    private static final int POLL_MS = 50;
    private static final float WHITE_ALPHA = 0.55f;

    private enum Icon { FIRE, JUMP, DODGE, USE, RELOAD, HEAD, CAR, NEXT, PREV, POWER, MEDKIT, REWIND, GAS, REVERSE,
        BRAKE, SLIDE, EXIT, WHEELIE, UP, DOWN, LEFT, RIGHT, PAUSE, BACK, SKIP, OK }

    /** Position is in percent of the view height from the given side and the bottom. */
    private final class Button {
        final int scenes, side;
        final float x, y, r;
        final Icon icon;
        final String label;
        final int[] controls;
        final boolean looks;     // Dragging it also turns the camera.
        int pointer = -1;
        float cx, cy, radius;

        Button(int scenes, int side, float x, float y, float r, Icon icon, String label, boolean looks, String... names) {
            this.label = label;
            this.scenes = scenes; this.side = side; this.x = x; this.y = y; this.r = r;
            this.icon = icon; this.looks = looks;
            controls = new int[names.length];
            for (int i = 0; i < names.length; i++) {
                controls[i] = Native.controlId(names[i]);
                if (controls[i] < 0) throw new IllegalArgumentException(names[i]);
            }
        }
        boolean visible() {
            if ((scenes >> scene & 1) == 0) return false;
            for (int id : controls) if ((live >>> id & 1) != 0) return true;
            return false;
        }
        void set(float value) {
            for (int id : controls) if (value == 0 || (live >>> id & 1) != 0) Native.control(id, value);
        }
    }

    /** What a finger that did not land on a button is doing. */
    private static final class Finger {
        int id; float x, y, startX, startY; int role; Button button; float carryX, carryY;
    }
    private static final int ROLE_BUTTON = 0, ROLE_STICK = 1, ROLE_LOOK = 2, ROLE_POINTER = 3;

    private static final int F = 1 << Native.FOOT, V = 1 << Native.VEHICLE, M = 1 << Native.MENU,
        C = 1 << Native.CUTSCENE, D = 1 << Native.DIALOG;

    private final List<Button> buttons = new ArrayList<>();
    private final List<Finger> fingers = new ArrayList<>();
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private final RectF rect = new RectF();
    private final int moveUp = Native.controlId("aim_up"), moveDown = Native.controlId("aim_down"),
        run = Native.controlId("run"), runBack = Native.controlId("run_backwards"),
        moveLeft = Native.controlId("aim_left"), moveRight = Native.controlId("aim_right"),
        turnLeft = Native.controlId("vehicle_turn_left"), turnRight = Native.controlId("vehicle_turn_right"),
        menuSelect = Native.controlId("menu_mouse_select"), pause = Native.controlId("menu_show");
    private final int[] dismiss = { Native.controlId("cutscene_fast_fwd"), Native.controlId("alt_skip"),
        Native.controlId("menu_select"), Native.controlId("tutorial_skip"),
        Native.controlId("skip_camera_flight") };
    private int scene = Native.LOADING;
    private long live;
    private boolean sprinting;
    private int ignoredTaps;     // Taps since the scene last changed.
    private boolean usingMouse;
    private int mouseButtons;
    private float mouseX, mouseY;
    private int cutLeft, cutRight;
    private float unit;          // One percent of the height.
    private final float density;

    HudView(Context context) {
        super(context);
        density = getResources().getDisplayMetrics().density;
        int saved = context.getSharedPreferences("hud", 0).getInt("lookSpeed", 3);
        lookSpeed = Math.max(0, Math.min(saved, LOOK_GAINS.length - 1));
        // On foot: right thumb fights, left thumb moves.
        add(F, RIGHT, 17, 30, 9.5f, Icon.FIRE, "FIRE", true, "shoot");
        add(F, RIGHT, 36, 14, 7.5f, Icon.JUMP, "JUMP", false, "jump");
        add(F, RIGHT, 38, 33, 7.5f, Icon.DODGE, "DIVE", false, "shootdodge");
        add(F, RIGHT, 17, 10, 6.5f, Icon.RELOAD, "RELOAD", false, "reload");
        add(F, RIGHT, 9, 51, 6.5f, Icon.HEAD, "AIM", true, "headshot");
        // One key on the PC (F): doors, pick-ups, ladders and getting into cars.
        add(F, RIGHT, 28, 53, 8, Icon.USE, "USE/ENTER", false, "use", "use_vehicle");
        // Weapons and items, both on foot and driving where the game reads them.
        add(F | V, RIGHT, 9, 73, 6, Icon.NEXT, "GUN +", false, "change_up");
        add(F | V, RIGHT, 23, 73, 6, Icon.PREV, "GUN -", false, "change_down");
        add(F | V, LEFT, 9, 66, 6, Icon.POWER, "POWER", false, "use_powerup");
        add(F | V, LEFT, 23, 66, 5, Icon.LEFT, "", false, "change_power_up_left");
        add(F | V, LEFT, 35, 66, 5, Icon.RIGHT, "", false, "change_power_up_right");
        add(F | V, LEFT, 9, 82, 6, Icon.MEDKIT, "HEAL", false, "use_medkit");
        add(F | V, LEFT, 23, 82, 6, Icon.REWIND, "REWIND", false, "rewind");
        // Driving: right thumb on the pedals, left thumb steers.
        add(V, LEFT, 13, 22, 11, Icon.LEFT, "", false, "vehicle_turn_left");
        add(V, LEFT, 38, 22, 11, Icon.RIGHT, "", false, "vehicle_turn_right");
        add(V, RIGHT, 14, 18, 10, Icon.GAS, "GAS", false, "Accelerate");
        add(V, RIGHT, 36, 13, 8, Icon.REVERSE, "REVERSE", false, "Decelerate");
        add(V, RIGHT, 55, 11, 6.5f, Icon.BRAKE, "BRAKE", false, "brake");
        add(V, RIGHT, 35, 33, 7, Icon.SLIDE, "DRIFT", false, "slide");
        add(V, RIGHT, 14, 43, 8, Icon.FIRE, "FIRE", true, "shoot");
        add(V, RIGHT, 33, 53, 8, Icon.CAR, "GET OUT", false, "use_vehicle");
        add(V, RIGHT, 53, 30, 7, Icon.EXIT, "LEAP OUT", false, "prepare_exit_stunt", "do_exit_stunt");
        add(V, RIGHT, 53, 48, 6, Icon.WHEELIE, "WHEELIE", false, "wheelie");
        add(V, LEFT, 9, 47, 5, Icon.UP, "LIFT", false, "operate_up");
        add(V, LEFT, 23, 47, 5, Icon.DOWN, "LOWER", false, "operate_down");
        // Menus take direct taps; the pad helps with lists and sliders.
        add(M, LEFT, 22, 33, 6, Icon.UP, "", false, "menu_up");
        add(M, LEFT, 22, 11, 6, Icon.DOWN, "", false, "menu_down");
        add(M, LEFT, 10, 22, 6, Icon.LEFT, "", false, "menu_left");
        add(M, LEFT, 34, 22, 6, Icon.RIGHT, "", false, "menu_right");
        add(M, RIGHT, 12, 22, 8, Icon.OK, "OK", false, "menu_select");
        add(M, RIGHT, 31, 14, 7, Icon.BACK, "BACK", false, "menu_back", "menu_cancel");
        add(F | V | C, RIGHT, 9, 90, 5, Icon.PAUSE, "", false, "menu_show");
        post(poll);
    }

    private void add(int scenes, int side, float x, float y, float r, Icon icon, String label, boolean looks,
                     String... names) {
        buttons.add(new Button(scenes, side, x, y, r, icon, label, looks, names));
    }

    private final Runnable poll = new Runnable() {
        @Override public void run() {
            int now = Native.scene();
            long nowLive = Native.liveControls();
            if (now != scene) {
                // A finger held through a scene change must not press what appears under it.
                cancelTouches();
                scene = now;
                ignoredTaps = 0;
                live = nowLive;
                invalidate();
            } else if (nowLive != live) {
                live = nowLive;
                invalidate();
            }
            if (isAttachedToWindow()) postDelayed(this, POLL_MS);
        }
    };

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        removeCallbacks(poll);
        post(poll);
    }
    @Override protected void onDetachedFromWindow() {
        removeCallbacks(poll);
        cancelTouches();
        super.onDetachedFromWindow();
    }

    void setCutout(WindowInsets insets) {
        cutLeft = cutRight = 0;
        if (Build.VERSION.SDK_INT >= 28) {
            DisplayCutout cutout = insets.getDisplayCutout();
            if (cutout != null) {
                cutLeft = cutout.getSafeInsetLeft();
                cutRight = cutout.getSafeInsetRight();
            }
        }
        layoutButtons();
    }

    @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) { layoutButtons(); }

    private void layoutButtons() {
        unit = getHeight() / 100f;
        for (Button b : buttons) {
            b.cx = b.side == LEFT ? cutLeft + b.x * unit : getWidth() - cutRight - b.x * unit;
            b.cy = getHeight() - b.y * unit;
            b.radius = b.r * unit;
        }
        invalidate();
    }

    // ---- input ----------------------------------------------------------

    @Override public boolean onTouchEvent(MotionEvent e) {
        if (e.isFromSource(android.view.InputDevice.SOURCE_MOUSE)) { mouse(e); return true; }
        if (usingMouse) { usingMouse = false; invalidate(); }
        int action = e.getActionMasked(), index = e.getActionIndex();
        switch (action) {
            case MotionEvent.ACTION_DOWN -> { cancelTouches(); down(e, index); }
            case MotionEvent.ACTION_POINTER_DOWN -> down(e, index);
            case MotionEvent.ACTION_MOVE -> {
                for (int i = 0; i < e.getPointerCount(); i++) {
                    Finger f = finger(e.getPointerId(i));
                    if (f != null) moved(f, e.getX(i), e.getY(i));
                }
            }
            case MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                Finger f = finger(e.getPointerId(index));
                if (f != null) { fingers.remove(f); release(f); }
            }
            case MotionEvent.ACTION_CANCEL -> cancelTouches();
        }
        invalidate();
        return true;
    }

    private Finger finger(int id) {
        for (Finger f : fingers) if (f.id == id) return f;
        return null;
    }

    private void down(MotionEvent e, int index) {
        Finger f = new Finger();
        f.id = e.getPointerId(index);
        f.x = f.startX = e.getX(index);
        f.y = f.startY = e.getY(index);
        Button best = null;
        float bestDistance = Float.MAX_VALUE;
        for (Button b : buttons) {
            if (b.pointer != -1 || !b.visible()) continue;
            float d = (float) Math.hypot(f.x - b.cx, f.y - b.cy);
            if (d <= b.radius * 1.2f && d - b.radius < bestDistance) { best = b; bestDistance = d - b.radius; }
        }
        if (best != null) {
            f.role = ROLE_BUTTON;
            f.button = best;
            best.pointer = f.id;
            if (best.icon == Icon.EXIT) leap(best); else best.set(1);
            Native.log("press " + best.icon);
            performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
        } else if (scene == Native.FOOT || scene == Native.VEHICLE) {
            boolean onStick = scene == Native.FOOT
                && Math.hypot(f.x - stickX(), f.y - stickY()) < stickRadius() * 1.5f;
            f.role = onStick && !has(ROLE_STICK) ? ROLE_STICK : ROLE_LOOK;
            if (f.role == ROLE_STICK) stick(f);
        } else if (onLookSpeed(f.x, f.y)) {
            nextLookSpeed();
            return;
        } else if (scene == Native.MENU && !has(ROLE_POINTER)) {
            f.role = ROLE_POINTER;
            Native.pointer(f.x, f.y);
        } else if (scene != Native.MENU) {
            // Videos, cutscenes, title and popups: a tap anywhere is every "continue" key.
            f.role = ROLE_POINTER;
            StringBuilder what = new StringBuilder("tap in scene " + scene + ":");
            for (int id : dismiss) {
                if ((live >>> id & 1) == 0) continue;
                what.append(' ').append(id);
                Native.control(id, 1);
                postDelayed(() -> Native.control(id, 0), 100);
            }
            Native.log(what.toString());
            ignoredTaps++;
        } else {
            return;
        }
        fingers.add(f);
    }

    private boolean has(int role) {
        for (Finger f : fingers) if (f.role == role) return true;
        return false;
    }

    private void moved(Finger f, float x, float y) {
        float dx = x - f.x, dy = y - f.y;
        f.x = x;
        f.y = y;
        if (f.role == ROLE_BUTTON && steers(f.button)) {
            // The thumb slides between the two steering arrows without lifting.
            for (Button b : buttons)
                if (b != f.button && b.pointer == -1 && steers(b) && b.visible()
                        && Math.hypot(x - b.cx, y - b.cy) < b.radius * 1.2f) {
                    f.button.set(0);
                    f.button.pointer = -1;
                    f.button = b;
                    b.pointer = f.id;
                    b.set(1);
                    return;
                }
        }
        if (f.role == ROLE_STICK) stick(f);
        else if (f.role == ROLE_LOOK || f.role == ROLE_BUTTON && f.button.looks) look(f, dx, dy);
        else if (f.role == ROLE_POINTER && scene == Native.MENU) Native.pointer(x, y);
    }

    private boolean steers(Button b) { return b.controls[0] == turnLeft || b.controls[0] == turnRight; }

    /**
     * The leap from a moving car is two steps on the PC: hold one button to lean
     * out of the door, then press another to jump while still holding the first.
     * One tap keeps leaning and repeats the jump until the player is out.
     */
    private void leap(Button b) {
        if (leapStart != 0) return;     // A second tap must not let go of the door.
        leapStart = SystemClock.uptimeMillis();
        Native.control(b.controls[0], 1);
        postDelayed(() -> leapStep(b, true), 500);
    }

    private void leapStep(Button b, boolean press) {
        long spent = SystemClock.uptimeMillis() - leapStart;
        boolean out = scene != Native.VEHICLE;
        if (out || spent > 3500 && b.pointer == -1) {
            Native.control(b.controls[1], 0);
            Native.control(b.controls[0], 0);
            Native.log("leap " + (out ? "done" : "gave up") + " after " + spent + " ms");
            leapStart = 0;
            return;
        }
        Native.control(b.controls[1], press ? 1 : 0);
        postDelayed(() -> leapStep(b, !press), 120);
    }

    // Look speed, changed by tapping the label shown over the game's menus.
    private static final float[] LOOK_GAINS = {0.6f, 0.85f, 1.1f, 1.4f, 1.8f, 2.3f, 3f};
    private int lookSpeed;
    private long leapStart;

    private boolean onLookSpeed(float x, float y) {
        return scene == Native.MENU && x > getWidth() - 46 * unit && y < 15 * unit;
    }

    private void nextLookSpeed() {
        lookSpeed = (lookSpeed + 1) % LOOK_GAINS.length;
        getContext().getSharedPreferences("hud", 0).edit().putInt("lookSpeed", lookSpeed).apply();
        Native.log("look speed " + (lookSpeed + 1));
        performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
        invalidate();
    }

    private void look(Finger f, float dx, float dy) {
        f.carryX += dx / density * LOOK_GAINS[lookSpeed];   // guest mouse counts per dp
        f.carryY += dy / density * LOOK_GAINS[lookSpeed];   // guest mouse counts per dp
        int x = (int) f.carryX, y = (int) f.carryY;
        f.carryX -= x;
        f.carryY -= y;
        if (x != 0 || y != 0) Native.mouseMove(x, y, 0);
    }

    // The stick stays in one place; the thumb is measured from its centre.
    private float stickRadius() { return 14 * unit; }
    private float stickX() { return cutLeft + 24 * unit; }
    private float stickY() { return getHeight() - 26 * unit; }

    private void stick(Finger f) {
        float r = stickRadius(), dx = f.x - stickX(), dy = f.y - stickY(), d = (float) Math.hypot(dx, dy);
        if (d > r) {
            dx *= r / d;
            dy *= r / d;
        }
        float x = dead(dx / r), y = dead(dy / r);
        if (scene == Native.FOOT) {
            walk(dx / r, dy / r);
        } else {
            Native.control(turnLeft, Math.max(0, -x));
            Native.control(turnRight, Math.max(0, x));
        }
    }

    /**
     * Same as W/S/A/D, each of which drives two actions: aim_* is the direction,
     * run and run_backwards are the speed (sub_73dc70, sub_73f7e0). Pushing the
     * stick all the way forward sprints, which the game wants as a double press.
     */
    private void walk(float x, float y) {
        float d = (float) Math.hypot(x, y);
        boolean on = d > 0.2f, side = on && Math.abs(x) > 0.42f * d, along = on && Math.abs(y) > 0.42f * d;
        boolean forward = along && y < 0, back = along && y > 0;
        Native.control(moveLeft, side && x < 0 ? 1 : 0);
        Native.control(moveRight, side && x > 0 ? 1 : 0);
        Native.control(moveUp, forward ? 1 : 0);
        Native.control(moveDown, back ? 1 : 0);
        Native.control(run, forward ? 1 : 0);
        Native.control(runBack, back ? 1 : 0);
        boolean sprint = forward && !side && d > (sprinting ? 0.6f : 0.9f);
        if (sprint && !sprinting) {
            pressRun();
            postDelayed(() -> { if (sprinting) pressRun(); }, 70);
        }
        sprinting = sprint;
    }

    /** Releasing and pressing within one frame reports a new press without a gap in the movement. */
    private void pressRun() {
        Native.control(run, 0);
        Native.control(run, 1);
    }

    private static float dead(float v) {
        float a = Math.abs(v);
        return a < 0.15f ? 0 : Math.signum(v) * (a - 0.15f) / 0.85f;
    }

    private void release(Finger f) {
        if (f.role == ROLE_BUTTON) {
            if (f.button.icon != Icon.EXIT) f.button.set(0);
            f.button.pointer = -1;
        } else if (f.role == ROLE_STICK) {
            for (int id : new int[]{moveUp, moveDown, moveLeft, moveRight, run, runBack, turnLeft, turnRight})
                Native.control(id, 0);
            sprinting = false;
        } else if (f.role == ROLE_POINTER && scene == Native.MENU) {
            // Select on release: the cursor has had time to highlight the entry.
            Native.pointer(f.x, f.y);
            Native.log("menu tap " + Math.round(f.x) + "," + Math.round(f.y));
            postDelayed(() -> Native.control(menuSelect, 1), 100);
            postDelayed(() -> Native.control(menuSelect, 0), 200);
        }
    }

    void cancelTouches() {
        for (Button b : buttons) b.pointer = -1;
        fingers.clear();
        sprinting = false;
        Native.releaseAll();
        invalidate();
    }

    /** Android back: leave a menu, otherwise pause. */
    void back() {
        String name = scene == Native.MENU ? "menu_back" : "menu_show";
        int id = Native.controlId(name);
        Native.control(id, 1);
        postDelayed(() -> Native.control(id, 0), 100);
    }

    /** A real mouse hides the touch controls and drives the game directly. */
    void mouse(MotionEvent e) {
        float x = e.getX(), y = e.getY();
        if (usingMouse && scene != Native.MENU)
            Native.mouseMove(Math.round(x - mouseX), Math.round(y - mouseY), 0);
        if (!usingMouse) { usingMouse = true; cancelTouches(); }
        mouseX = x;
        mouseY = y;
        if (scene == Native.MENU) Native.pointer(x, y);
        if (e.getActionMasked() == MotionEvent.ACTION_SCROLL)
            Native.mouseMove(0, 0, Math.round(120 * e.getAxisValue(MotionEvent.AXIS_VSCROLL)));
        int now = e.getActionMasked() == MotionEvent.ACTION_CANCEL ? 0 : e.getButtonState();
        for (int i = 0; i < 3; i++)
            if (((now ^ mouseButtons) >> i & 1) != 0) Native.mouseButton(i, (now >> i & 1) != 0);
        mouseButtons = now;
    }

    // ---- drawing --------------------------------------------------------

    @Override protected void onDraw(Canvas canvas) {
        if (usingMouse || scene == Native.LOADING) return;
        if (scene == Native.DIALOG || scene == Native.CUTSCENE || scene == Native.VIDEO) hint(canvas);
        if (scene == Native.MENU) lookSpeedLabel(canvas);
        if (scene == Native.FOOT) {
            float r = stickRadius(), x = stickX(), y = stickY(), dx = 0, dy = 0;
            for (Finger f : fingers) {
                if (f.role != ROLE_STICK) continue;
                dx = f.x - x;
                dy = f.y - y;
                float d = (float) Math.hypot(dx, dy);
                if (d > r) { dx *= r / d; dy *= r / d; }
            }
            fill(0x000000, 0.25f);
            canvas.drawCircle(x, y, r, paint);
            stroke(0xFFFFFF, 0.4f, 0.4f * unit);
            canvas.drawCircle(x, y, r, paint);
            fill(0xE8532B, has(ROLE_STICK) ? 0.75f : 0.45f);
            canvas.drawCircle(x + dx, y + dy, r * 0.42f, paint);
        }
        for (Button b : buttons) {
            if (!b.visible()) continue;
            boolean held = b.pointer != -1;
            fill(held ? 0xE8532B : 0x000000, held ? 0.7f : 0.32f);
            canvas.drawCircle(b.cx, b.cy, b.radius, paint);
            stroke(0xFFFFFF, held ? 0.9f : 0.4f, 0.35f * unit);
            canvas.drawCircle(b.cx, b.cy, b.radius, paint);
            canvas.save();
            boolean text = !b.label.isEmpty();
            canvas.translate(b.cx, b.cy - (text ? b.radius * 0.18f : 0));
            float scale = b.radius / (text ? 30f : 24f);
            canvas.scale(scale, scale);
            icon(canvas, b.icon, held ? 1 : WHITE_ALPHA + 0.25f);
            canvas.restore();
            if (text) {
                paint.setTextAlign(Paint.Align.CENTER);
                paint.setTextSize(b.radius * 0.36f);
                float width = paint.measureText(b.label), room = b.radius * 1.35f;
                if (width > room) paint.setTextSize(b.radius * 0.36f * room / width);
                fill(0xFFFFFF, held ? 1 : 0.9f);
                canvas.drawText(b.label, b.cx, b.cy + b.radius * 0.66f, paint);
            }
        }
    }

    private void lookSpeedLabel(Canvas canvas) {
        float left = getWidth() - 44 * unit, right = getWidth() - 4 * unit, top = 4 * unit, bottom = 13 * unit;
        fill(0x000000, 0.45f);
        canvas.drawRoundRect(left, top, right, bottom, 3 * unit, 3 * unit, paint);
        paint.setTextAlign(Paint.Align.CENTER);
        paint.setTextSize(4 * unit);
        fill(0xFFFFFF, 0.9f);
        canvas.drawText("LOOK SPEED " + (lookSpeed + 1) + "/" + LOOK_GAINS.length, (left + right) / 2, 10 * unit, paint);
    }

    private void hint(Canvas canvas) {
        boolean any = false;
        for (int id : dismiss) any |= (live >>> id & 1) != 0;
        if (!any) return;
        // Some sequences, such as dying, have no key that ends them.
        String text = ignoredTaps > 2 ? "PLEASE WAIT" : scene == Native.DIALOG ? "TAP TO CONTINUE" : "TAP TO SKIP";
        paint.setTextSize(4 * unit);
        paint.setTextAlign(Paint.Align.CENTER);
        float half = paint.measureText(text) / 2 + 3 * unit, cx = getWidth() / 2f, cy = getHeight() - 7 * unit;
        fill(0x000000, 0.4f);
        rect.set(cx - half, cy - 3.6f * unit, cx + half, cy + 3.6f * unit);
        canvas.drawRoundRect(rect, 3.6f * unit, 3.6f * unit, paint);
        fill(0xFFFFFF, 0.85f);
        canvas.drawText(text, cx, cy + 1.4f * unit, paint);
    }

    private void fill(int rgb, float alpha) {
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(rgb | Math.round(alpha * 255) << 24);
    }
    private void stroke(int rgb, float alpha, float width) {
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeCap(Paint.Cap.ROUND);
        paint.setStrokeJoin(Paint.Join.ROUND);
        paint.setStrokeWidth(width);
        paint.setColor(rgb | Math.round(alpha * 255) << 24);
    }

    private void lines(Canvas c, float... p) {
        path.rewind();
        path.moveTo(p[0], p[1]);
        for (int i = 2; i < p.length; i += 2) path.lineTo(p[i], p[i + 1]);
        c.drawPath(path, paint);
    }

    /** Icons live in a circle of radius 24 around the origin. */
    private void icon(Canvas c, Icon icon, float alpha) {
        stroke(0xFFFFFF, alpha, 2.6f);
        switch (icon) {
            case FIRE -> {
                c.drawCircle(0, 0, 9, paint);
                c.drawLine(0, -15, 0, -5, paint); c.drawLine(0, 15, 0, 5, paint);
                c.drawLine(-15, 0, -5, 0, paint); c.drawLine(15, 0, 5, 0, paint);
            }
            case JUMP -> { lines(c, -9, -1, 0, -11, 9, -1); lines(c, -9, 9, 0, -1, 9, 9); }
            case DODGE -> {            // A diving figure.
                c.drawCircle(10, -7, 3.5f, paint);
                lines(c, 6, -3, -4, 2, -13, 1); lines(c, -4, 2, -11, 9); lines(c, 4, -2, 13, 3);
            }
            case USE -> {              // A hand on a lever.
                c.drawCircle(0, -6, 5, paint); lines(c, 0, -1, 0, 9); lines(c, -8, 11, 8, 11);
            }
            case RELOAD, REWIND -> {
                rect.set(-10, -10, 10, 10);
                boolean back = icon == Icon.REWIND;
                c.save();
                if (back) c.scale(-1, 1);
                c.drawArc(rect, -60, 290, false, paint);
                lines(c, 5, -15, 5, -8.5f, 12, -8.5f);
                c.restore();
                if (back) lines(c, 0, -5, 0, 1, 4, 3);
            }
            case HEAD -> {
                c.drawCircle(0, -3, 7, paint); lines(c, -10, 12, -6, 6, 6, 6, 10, 12);
                c.drawLine(0, -15, 0, -12, paint); c.drawLine(-12, -3, -9, -3, paint); c.drawLine(9, -3, 12, -3, paint);
            }
            case CAR, EXIT -> {
                lines(c, -13, 6, -13, 0, -9, -1, -6, -7, 6, -7, 9, -1, 13, 0, 13, 6, -13, 6);
                c.drawCircle(-7, 7, 2.8f, paint); c.drawCircle(7, 7, 2.8f, paint);
                if (icon == Icon.EXIT) lines(c, -4, -12, 0, -16, 4, -12);
            }
            case NEXT, PREV -> {       // Pistol with an arrow.
                lines(c, -11, -6, 10, -6, 10, -1, -3, -1, -5, 8, -11, 8, -9, -1, -11, -6);
                if (icon == Icon.NEXT) lines(c, 4, 5, 9, 9, 4, 13); else lines(c, 9, 5, 4, 9, 9, 13);
            }
            case POWER -> lines(c, 3, -13, -7, 2, 0, 2, -3, 13, 7, -3, 0, -3, 3, -13);
            case MEDKIT -> {
                rect.set(-11, -8, 11, 10); c.drawRoundRect(rect, 2, 2, paint);
                lines(c, -4, -8, -4, -12, 4, -12, 4, -8);
                c.drawLine(0, -3, 0, 5, paint); c.drawLine(-4, 1, 4, 1, paint);
            }
            case GAS -> { lines(c, -9, 3, 0, -7, 9, 3); lines(c, -9, 11, 0, 1, 9, 11); }
            case REVERSE -> { lines(c, -9, -7, 0, 3, 9, -7); lines(c, -9, 1, 0, 11, 9, 1); }
            case BRAKE -> { c.drawCircle(0, 0, 8, paint); c.drawLine(0, -4, 0, 1, paint); c.drawPoint(0, 4, paint);
                rect.set(-14, -14, 14, 14); c.drawArc(rect, 140, 80, false, paint); c.drawArc(rect, -40, 80, false, paint); }
            case SLIDE -> {
                path.rewind(); path.moveTo(-9, 11); path.cubicTo(-9, 0, 3, 2, 3, -10);
                path.moveTo(0, 11); path.cubicTo(0, 3, 11, 2, 11, -10); c.drawPath(path, paint);
            }
            case WHEELIE -> { c.drawCircle(-7, 7, 4.5f, paint); c.drawCircle(8, -5, 4.5f, paint);
                lines(c, -7, 7, -1, -4, 8, -5); lines(c, -1, -4, -3, -10); }
            case UP -> lines(c, -9, 5, 0, -6, 9, 5);
            case DOWN -> lines(c, -9, -5, 0, 6, 9, -5);
            case LEFT -> lines(c, 5, -9, -6, 0, 5, 9);
            case RIGHT -> lines(c, -5, -9, 6, 0, -5, 9);
            case PAUSE -> { c.drawLine(-5, -8, -5, 8, paint); c.drawLine(5, -8, 5, 8, paint); }
            case BACK -> { lines(c, -4, -9, -11, -2, -4, 5); lines(c, -11, -2, 9, -2, 9, 9, 0, 9); }
            case SKIP -> { lines(c, -9, -8, 1, 0, -9, 8); lines(c, 0, -8, 10, 0, 0, 8); }
            case OK -> lines(c, -10, 0, -3, 7, 10, -8);
        }
    }
}
