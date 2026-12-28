package io.github.mk8redux;

import android.app.Activity;
import android.content.Intent;
import android.content.IntentFilter;
import android.hardware.display.DisplayManager;
import android.os.BatteryManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.view.Display;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import java.io.File;
import java.util.ArrayList;
import java.util.List;

/** The game, in a process of its own. android/app.c is the other side of it. */
public final class Game extends Activity implements SurfaceHolder.Callback, DisplayManager.DisplayListener {
    static {
        System.loadLibrary("start");
    }

    private static native void window(Surface surface, float hertz);
    static native void event(int type, int code, int value);
    private native void start(String folder, String log, String[] settings, String[] arguments);

    /** Buttons and axes as runtime/pad.c numbers them, event types as the kernel. */
    static final int KEY = 1, AXIS = 3, A = 305, B = 304, X = 307, Y = 308, L1 = 310, R1 = 311, L2 = 312, R2 = 313, SELECT = 314, START = 315, L3 = 317, R3 = 318,
            UP = 544, DOWN = 545, LEFT = 546, RIGHT = 547, MENU = 708;
    private static final int PAUSE = 119, AGAIN = 100;   // PAUSE opens the menu if it isn't; AGAIN as in app.c
    private static boolean started;

    private final Handler handler = new Handler(Looper.getMainLooper());
    private Touch touch;
    private Surface surface;
    private float wanted = 60;
    private long came;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        WindowManager.LayoutParams how = getWindow().getAttributes();
        how.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        // the game makes 60 pictures a second: the slowest rate the display has from there on, which also saves battery
        Display.Mode best = mode(60);
        how.preferredDisplayModeId = best.getModeId();
        wanted = best.getRefreshRate();
        getWindow().setAttributes(how);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        SurfaceView screen = new SurfaceView(this);
        screen.getHolder().addCallback(this);
        touch = new Touch(this);
        FrameLayout both = new FrameLayout(this);
        both.setBackgroundColor(0xff000000);
        both.addView(screen);
        both.addView(touch);
        setContentView(both);
        getSystemService(DisplayManager.class).registerDisplayListener(this, handler);
    }

    @Override
    protected void onDestroy() {
        getSystemService(DisplayManager.class).unregisterDisplayListener(this);
        super.onDestroy();
        if (isFinishing()) {                   // closed from the list of recent apps
            Process.killProcess(Process.myPid());
        }
    }

    /** The display's mode at its size refreshing at least so many times a second, the fastest where none does. */
    private Display.Mode mode(float rate) {
        Display.Mode now = getDisplay().getMode(), best = null;
        for (Display.Mode m : getDisplay().getSupportedModes()) {
            if (m.getPhysicalWidth() != now.getPhysicalWidth() || m.getPhysicalHeight() != now.getPhysicalHeight()) {
                continue;
            }
            boolean enough = m.getRefreshRate() >= rate - 1, had = best != null && best.getRefreshRate() >= rate - 1;
            if (best == null || (enough ? !had || m.getRefreshRate() < best.getRefreshRate() : !had && m.getRefreshRate() > best.getRefreshRate())) {
                best = m;
            }
        }
        return best == null ? now : best;
    }

    /** From app.c, on a thread of its own: for pictures in between, or back. */
    private void refreshAt(float rate) {
        runOnUiThread(() -> {
            WindowManager.LayoutParams how = getWindow().getAttributes();
            int id = mode(rate).getModeId();
            if (how.preferredDisplayModeId != id) {
                how.preferredDisplayModeId = id;
                getWindow().setAttributes(how);
            }
        });
    }

    /** From app.c, on a thread of its own: a thousand times the battery's percentage plus its tenths of a degree, or -1. */
    private int battery() {
        Intent now = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        int scale = now == null ? 0 : now.getIntExtra(BatteryManager.EXTRA_SCALE, 0);
        return scale <= 0 ? -1 : now.getIntExtra(BatteryManager.EXTRA_LEVEL, 0) * 100 / scale * 1000 + Math.max(0, Math.min(999, now.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0)));
    }

    /** From app.c, on a thread of its own, once the game wants it. */
    private boolean second() { return SecondScreen.show(this); }

    @Override
    protected void onStop() {
        SecondScreen.hide(this);
        super.onStop();
    }

    @Override
    protected void onStart() {
        super.onStart();
        SecondScreen.back(this);
    }

    @Override
    protected void onPause() {
        touch.release();
        if (started) {
            press(PAUSE, true);
            press(PAUSE, false);
        }
        super.onPause();
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideBars();                            // on a handheld with two screens the focus may stay on the other one
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused) {
            hideBars();
        }
    }

    private void hideBars() {
        WindowInsetsController bars = getWindow().getInsetsController();
        if (bars != null) {
            bars.hide(WindowInsets.Type.systemBars());
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        }
    }

    // --- the window ---

    @Override
    public void surfaceCreated(SurfaceHolder holder) {}

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        surface = holder.getSurface();
        if (started) {
            window(surface, getDisplay().getRefreshRate());
        } else {
            came = SystemClock.uptimeMillis();
            handler.removeCallbacks(begin);
            begin.run();
        }
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        surface = null;
        handler.removeCallbacks(begin);
        window(null, 0);
    }

    @Override
    public void onDisplayChanged(int display) {
        if (started && surface != null && Math.abs(getDisplay().getRefreshRate() - wanted) > 1) {
            wanted = getDisplay().getRefreshRate();
            window(surface, wanted);
        }
    }

    @Override
    public void onDisplayAdded(int display) {}

    @Override
    public void onDisplayRemoved(int display) {}

    /** Once the display is at the rate asked for, or after a second as it is; and lying on its side, which it may still turn to. */
    private final Runnable begin = new Runnable() {
        @Override
        public void run() {
            if (started || surface == null) {
                return;
            }
            boolean ready = Math.abs(getDisplay().getRefreshRate() - wanted) < 1 && touch.getWidth() > touch.getHeight();
            if (!ready && SystemClock.uptimeMillis() - came < 1000) {
                handler.postDelayed(this, 50);
                return;
            }
            started = true;
            wanted = getDisplay().getRefreshRate();
            window(surface, wanted);
            File home = Places.home(Game.this), shared = Places.shared(Game.this), log = new File(shared, "log.txt"), saves = new File(shared, "saves");
            log.renameTo(new File(shared, "log.last.txt"));
            saves.mkdirs();
            new File(home, "shaders/spirv").mkdirs();
            List<String> settings = new ArrayList<>(List.of("PATH=" + Places.tools(Game.this) + ":" + System.getenv("PATH"),
                    // as scripts/play.sh has them for a large handheld, without what is for its own driver
                    "PANEL=1", "VULKAN=libvulkan.so", "SPIRV=shaders/spirv", "PIPELINES=shaders/pipelines", "CODE_PAGES=0", "FRAME_CAP=60", "HIDE=4", "DYNRES=auto", "OWN_WALKS=1", "HELPS=1",
                    "SOLO=60", "LATE_SIGNAL=1", "LIGHTS_EVERY=2", "GLOW_EVERY=2", "PARTICLES=1", "KART_EVERY=1", "KART_FAR=1000", "KART_LOD=0.08"));
            if (getSystemService(DisplayManager.class).getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION).length > 0) {
                settings.addAll(List.of("PANEL_TWO=1", "BOTTOM=1"));
            }
            String state = getIntent().getStringExtra("state");
            if (state != null) {
                settings.add("LOAD_STATE=" + state);
            }
            start(home.getPath(), log.getPath(), settings.toArray(new String[0]), new String[] {"game/image.bin", "game/content", saves.getPath()});
        }
    };

    /** From app.c, on a thread of its own, right before the process ends. */
    private void ended(int code, String state) {
        if (code != 0) {
            startActivity(new Intent(this, Launcher.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra(code == AGAIN ? "again" : "failed", true).putExtra("state", state));
        }
        java.util.concurrent.CountDownLatch done = new java.util.concurrent.CountDownLatch(1);
        handler.post(() -> {
            finishAndRemoveTask();
            done.countDown();
        });
        try {
            done.await(1, java.util.concurrent.TimeUnit.SECONDS);
        } catch (InterruptedException ignored) {
        }
    }

    // --- the gamepad ---

    static void press(int code, boolean down) { event(KEY, code, down ? 1 : 0); }

    private static int button(int key) {
        switch (key) {
            case KeyEvent.KEYCODE_BUTTON_A: return A;
            case KeyEvent.KEYCODE_BUTTON_B: return B;
            case KeyEvent.KEYCODE_BUTTON_X: return X;
            case KeyEvent.KEYCODE_BUTTON_Y: return Y;
            case KeyEvent.KEYCODE_BUTTON_L1: return L1;
            case KeyEvent.KEYCODE_BUTTON_R1: return R1;
            case KeyEvent.KEYCODE_BUTTON_L2: return L2;
            case KeyEvent.KEYCODE_BUTTON_R2: return R2;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return L3;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return R3;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return SELECT;
            case KeyEvent.KEYCODE_BUTTON_START: return START;
            case KeyEvent.KEYCODE_BUTTON_MODE: case KeyEvent.KEYCODE_MENU: case KeyEvent.KEYCODE_BACK: case KeyEvent.KEYCODE_ESCAPE: return MENU;
            case KeyEvent.KEYCODE_DPAD_UP: return UP;
            case KeyEvent.KEYCODE_DPAD_DOWN: return DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT: return LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return RIGHT;
            default: return 0;
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        int code = button(e.getKeyCode());
        if (code == 0) {
            return super.dispatchKeyEvent(e);
        }
        if (e.getKeyCode() != KeyEvent.KEYCODE_BACK) {
            touch.hide();
        }
        if (e.getRepeatCount() == 0 && e.getAction() != KeyEvent.ACTION_MULTIPLE) {
            // a pad's triggers come as both a button and an axis; the axis has it then
            boolean trigger = (code == L2 || code == R2) && e.getDevice() != null && triggers(e.getDevice());
            if (!trigger) {
                press(code, e.getAction() == KeyEvent.ACTION_DOWN);
            }
        }
        return true;
    }

    private static boolean triggers(InputDevice d) {
        return d.getMotionRange(MotionEvent.AXIS_LTRIGGER) != null || d.getMotionRange(MotionEvent.AXIS_BRAKE) != null;
    }

    private final int[] sticks = new int[4];
    private final boolean[] held = new boolean[6];

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (!e.isFromSource(InputDevice.SOURCE_JOYSTICK) || e.getAction() != MotionEvent.ACTION_MOVE) {
            return super.dispatchGenericMotionEvent(e);
        }
        float x = e.getAxisValue(MotionEvent.AXIS_Z), y = e.getAxisValue(MotionEvent.AXIS_RZ);
        InputDevice d = e.getDevice();
        if (d != null && d.getMotionRange(MotionEvent.AXIS_Z) == null) {
            x = e.getAxisValue(MotionEvent.AXIS_RX);
            y = e.getAxisValue(MotionEvent.AXIS_RY);
        }
        float[] now = {e.getAxisValue(MotionEvent.AXIS_X), e.getAxisValue(MotionEvent.AXIS_Y), x, y};
        for (int i = 0; i < 4; i++) {
            int value = Math.round(now[i] * 1000);
            if (Math.abs(value) > 500) {
                touch.hide();
            }
            if (value != sticks[i]) {
                event(AXIS, new int[] {0, 1, 3, 4}[i], sticks[i] = value);
            }
        }
        float across = e.getAxisValue(MotionEvent.AXIS_HAT_X), down = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
        boolean[] on = {Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE)) > 0.5f,
            Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS)) > 0.5f, down < -0.5f, down > 0.5f, across < -0.5f, across > 0.5f};
        for (int i = 0; i < 6; i++) {
            if (on[i] != held[i]) {
                touch.hide();
                press(new int[] {L2, R2, UP, DOWN, LEFT, RIGHT}[i], held[i] = on[i]);
            }
        }
        return true;
    }
}
