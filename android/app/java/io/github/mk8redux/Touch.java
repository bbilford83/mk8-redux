package io.github.mk8redux;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.view.DisplayCutout;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;
import java.util.HashSet;
import java.util.Set;

/** The controls on the screen, over the game. They hide when a gamepad is used and come back with a touch. */
final class Touch extends View {
    private static final class Button {
        final String label;
        final int code;
        float x, y, r;

        Button(String label, int code) {
            this.label = label;
            this.code = code;
        }
    }

    private final Button[] buttons = {new Button("A", Game.A), new Button("B", Game.B), new Button("X", Game.X), new Button("Y", Game.Y), new Button("L", Game.L1), new Button("R", Game.R1),
        new Button("+", Game.START), new Button("Menu", Game.MENU), new Button("▲", Game.UP), new Button("▼", Game.DOWN), new Button("◀", Game.LEFT), new Button("▶", Game.RIGHT)};
    private final float dp = getResources().getDisplayMetrics().density;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private Set<Integer> pressed = new HashSet<>();
    private int thumb = -1;                    // the finger on the stick
    private float homeX, homeY, stickX, stickY, atX, atY, reach;
    private boolean shown = true;

    Touch(Context context) {
        super(context);
        shown = context.getPackageManager().hasSystemFeature("android.hardware.touchscreen");
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            shown &= d == null || d.isVirtual() || !d.supportsSource(InputDevice.SOURCE_GAMEPAD | InputDevice.SOURCE_JOYSTICK);
        }
    }

    void hide() {
        if (shown) {
            shown = false;
            release();
            invalidate();
        }
    }

    /** Nothing stays held. */
    void release() {
        press(new HashSet<>());
        if (thumb >= 0) {
            thumb = -1;
            stick(0, 0);
        }
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldWidth, int oldHeight) { place(); }

    @Override
    public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        post(this::place);
        return insets;
    }

    private void place() {
        WindowInsets insets = getRootWindowInsets();
        DisplayCutout cut = insets == null ? null : insets.getDisplayCutout();
        // smaller where the screen is: these are for one 360 high
        float u = Math.min(dp, getHeight() / 360f), left = cut == null ? 0 : cut.getSafeInsetLeft(), right = getWidth() - (cut == null ? 0 : cut.getSafeInsetRight()), low = getHeight(), middle = getWidth() / 2f;
        float x = right - 116 * u, y = low - 122 * u;
        float[][] at = {{x + 52 * u, y, 32}, {x, y + 52 * u, 32}, {x, y - 52 * u, 32}, {x - 52 * u, y, 32}, {left + 64 * u, 48 * u, 34}, {right - 64 * u, 48 * u, 34},
            {middle + 44 * u, 28 * u, 22}, {middle - 44 * u, 28 * u, 22}, {left + 220 * u, low - 104 * u, 20}, {left + 220 * u, low - 32 * u, 20}, {left + 184 * u, low - 68 * u, 20}, {left + 256 * u, low - 68 * u, 20}};
        for (int i = 0; i < buttons.length; i++) {
            buttons[i].x = at[i][0];
            buttons[i].y = at[i][1];
            buttons[i].r = at[i][2] * u;
        }
        reach = 56 * u;
        homeX = left + 92 * u;
        homeY = low - 150 * u;
        invalidate();
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (e.getActionMasked() == MotionEvent.ACTION_CANCEL) {
            release();
            invalidate();
            return true;
        }
        shown = true;
        int up = e.getActionMasked() == MotionEvent.ACTION_UP || e.getActionMasked() == MotionEvent.ACTION_POINTER_UP ? e.getActionIndex() : -1;
        if (up >= 0 && e.getPointerId(up) == thumb) {
            thumb = -1;
            stick(0, 0);
        }
        Set<Integer> now = new HashSet<>();
        for (int i = 0; i < e.getPointerCount(); i++) {
            if (i == up) {
                continue;
            }
            float x = e.getX(i), y = e.getY(i);
            if (e.getPointerId(i) == thumb) {
                float dx = (x - stickX) / reach, dy = (y - stickY) / reach, size = Math.max((float) Math.hypot(dx, dy), 1);
                stick(dx / size, dy / size);
                continue;
            }
            Button hit = null;
            float nearest = 1.35f;             // a little around them counts too
            for (Button b : buttons) {
                float far = (float) Math.hypot(x - b.x, y - b.y) / b.r;
                if (far < nearest) {
                    nearest = far;
                    hit = b;
                }
            }
            if (hit != null) {
                now.add(hit.code);
            } else if (thumb < 0 && i == e.getActionIndex() && (e.getActionMasked() == MotionEvent.ACTION_DOWN || e.getActionMasked() == MotionEvent.ACTION_POINTER_DOWN)
                    && x < getWidth() * 0.45f && y > getHeight() * 0.25f) {
                thumb = e.getPointerId(i);     // the stick is where the thumb comes down
                stickX = x;
                stickY = y;
            }
        }
        press(now);
        invalidate();
        return true;
    }

    private void press(Set<Integer> now) {
        for (int code : pressed) {
            if (!now.contains(code)) {
                Game.press(code, false);
            }
        }
        for (int code : now) {
            if (!pressed.contains(code)) {
                Game.press(code, true);
            }
        }
        pressed = now;
    }

    private void stick(float x, float y) {
        atX = x;
        atY = y;
        Game.event(Game.AXIS, 0, Math.round(x * 1000));
        Game.event(Game.AXIS, 1, Math.round(y * 1000));
    }

    private void circle(Canvas c, float x, float y, float r, boolean on) {
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(on ? 0x70ffffff : 0x28000000);
        c.drawCircle(x, y, r, paint);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(1.5f * dp);
        paint.setColor(0x80ffffff);
        c.drawCircle(x, y, r, paint);
    }

    @Override
    protected void onDraw(Canvas c) {
        if (!shown) {
            return;
        }
        paint.setTextAlign(Paint.Align.CENTER);
        for (Button b : buttons) {
            circle(c, b.x, b.y, b.r, pressed.contains(b.code));
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(0xc0ffffff);
            paint.setTextSize(b.r * (b.label.length() > 1 ? 0.62f : 0.8f));
            c.drawText(b.label, b.x, b.y - (paint.ascent() + paint.descent()) / 2, paint);
        }
        float x = thumb < 0 ? homeX : stickX, y = thumb < 0 ? homeY : stickY;
        circle(c, x, y, reach, false);
        circle(c, x + atX * reach, y + atY * reach, reach * 0.45f, thumb >= 0);
    }
}
