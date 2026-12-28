package io.github.mk8redux;

import android.Manifest;
import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.PendingIntent;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import org.json.JSONArray;
import org.json.JSONObject;

/** The app's first page: installs the player's own game, then starts it. */
public final class Launcher extends Activity {
    private static final String RELEASES = "https://api.github.com/repos/whovian64/mk8-redux/releases/latest";
    private static final int PICK_FILE = 1, PICK_FOLDER = 2;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private TextView text;
    private ProgressBar bar;
    private Button play, file, folder, cancel, remove, update;
    private String notice = "", updateOut, updateFrom;   // a newer version, and its app's address
    private int updating = -1;                           // percent downloaded

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setGravity(Gravity.CENTER);
        int edge = dp(24);
        page.setPadding(edge, edge, edge, edge);
        TextView title = new TextView(this);
        title.setText("MK8 Redux");
        title.setTextSize(28);
        title.setGravity(Gravity.CENTER);
        page.addView(title);
        text = new TextView(this);
        text.setTextSize(16);
        text.setGravity(Gravity.CENTER);
        text.setPadding(0, dp(12), 0, dp(16));
        page.addView(text, new LinearLayout.LayoutParams(dp(420), LinearLayout.LayoutParams.WRAP_CONTENT));
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        page.addView(bar, new LinearLayout.LayoutParams(dp(320), LinearLayout.LayoutParams.WRAP_CONTENT));
        play = button(page, "Play", v -> play(null));
        file = button(page, "Choose .wua file", v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), PICK_FILE));
        folder = button(page, "Choose dumped folder", v -> pickFolder());
        cancel = button(page, "Cancel", v -> Builder.cancel());
        update = button(page, "", v -> update());
        remove = button(page, "Delete game", v -> new AlertDialog.Builder(this).setTitle("Delete game?")
                .setMessage("Frees about 5 GB. Saves are kept. To play again, install the game again.")
                .setPositiveButton("Delete", (d, w) -> remove()).setNegativeButton("Cancel", null).show());
        ScrollView all = new ScrollView(this);
        all.setFillViewport(true);
        all.addView(page);
        all.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return insets;
        });
        setContentView(all);
        try {
            Places.engine(this);
        } catch (IOException error) {
            notice = "The app's files can't be unpacked. Free up space and open it again.";
        }
        if (Build.VERSION.SDK_INT >= 33) {
            requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, 0);
        }
        again(getIntent());
        lookForUpdate();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if ("installed".equals(intent.getAction())) {
            installed(intent);
            return;
        }
        again(intent);
    }

    @Override
    protected void onResume() {
        super.onResume();
        handler.post(refresh);
    }

    @Override
    protected void onPause() {
        handler.removeCallbacks(refresh);
        super.onPause();
    }

    private int dp(int n) { return Math.round(n * getResources().getDisplayMetrics().density); }

    private Button button(LinearLayout page, String label, View.OnClickListener use) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setOnClickListener(use);
        page.addView(b, new LinearLayout.LayoutParams(dp(320), LinearLayout.LayoutParams.WRAP_CONTENT));
        return b;
    }

    private static void show(View v, boolean on) { v.setVisibility(on ? View.VISIBLE : View.GONE); }

    /** The page as things are now, twice a second while something is installed. */
    private final Runnable refresh = new Runnable() {
        @Override
        public void run() {
            boolean busy = Builder.busy, ready = !busy && Places.ready(Launcher.this), old = !busy && !ready && Places.unpacked(Launcher.this);
            show(bar, busy);
            show(cancel, busy);
            show(play, ready || old);
            play.setText(old ? "Update game files" : "Play");
            show(file, !busy && !ready && !old);
            show(folder, !busy && !ready && !old);
            show(remove, ready || old);
            show(update, updateOut != null && !busy && updating < 0);
            update.setText("Update MK8 Redux to " + updateOut);
            if (updating >= 0) {
                for (View v : new View[] {play, file, folder, remove}) {
                    show(v, false);
                }
                show(bar, true);
                bar.setIndeterminate(false);
                bar.setProgress(updating);
                text.setText("Downloading update " + updating + " %");
                handler.postDelayed(this, 500);
                return;
            }
            if (busy) {
                bar.setIndeterminate(Builder.percent == 0);
                bar.setProgress(Builder.percent);
                text.setText(Builder.stage + (Builder.percent > 0 ? " " + Builder.percent + " %" : "") + "\nYou can leave the app meanwhile.");
                handler.postDelayed(this, 500);
                return;
            }
            String problem = Builder.error != null ? Builder.error : notice;
            text.setText((problem.isEmpty() ? "" : problem + "\n\n") + (ready ? "Ready to play." : old ? "The app was updated. Some of the game's files have to be made again."
                    : "Install your own Mario Kart 8 for the Wii U: the US version without updates, as a .wua file or a dumped folder. It takes several minutes and 6 GB of free space."));
        }
    };

    // --- a newer app, as in Pocket Native ---

    /** whether release version a, as 1.2.3, is newer than b. */
    private static boolean newer(String a, String b) {
        String[] x = a.split("\\."), y = b.split("\\.");
        for (int i = 0; i < Math.max(x.length, y.length); i++) {
            int p = i < x.length ? parse(x[i]) : 0, q = i < y.length ? parse(y[i]) : 0;
            if (p != q) {
                return p > q;
            }
        }
        return false;
    }

    private static int parse(String number) {
        try {
            return Integer.parseInt(number.replaceAll("[^0-9]", ""));
        } catch (NumberFormatException error) {
            return 0;
        }
    }

    private static HttpURLConnection open(String address) throws IOException {
        HttpURLConnection connection = (HttpURLConnection) new URL(address).openConnection();
        connection.setConnectTimeout(10000);
        connection.setReadTimeout(20000);
        connection.setRequestProperty("User-Agent", "mk8-redux");
        return connection;
    }

    /** A newer release with an app looked for as the page opens, a button for it when there is one. */
    private void lookForUpdate() {
        new Thread(() -> {
            try (InputStream in = open(RELEASES).getInputStream()) {
                ByteArrayOutputStream all = new ByteArrayOutputStream();
                copy(in, all, 0);
                JSONObject release = new JSONObject(all.toString("UTF-8"));
                String latest = release.getString("tag_name").replaceFirst("^v", "");
                JSONArray assets = release.getJSONArray("assets");
                for (int i = 0; i < assets.length(); i++) {
                    JSONObject asset = assets.getJSONObject(i);
                    if (asset.getString("name").endsWith(".apk") && newer(latest, getPackageManager().getPackageInfo(getPackageName(), 0).versionName)) {
                        updateFrom = asset.getString("browser_download_url");
                        updateOut = latest;
                        handler.post(refresh);
                    }
                }
            } catch (IOException | org.json.JSONException | PackageManager.NameNotFoundException offline) {
                // looked for again the next time
            }
        }).start();
    }

    private void copy(InputStream in, OutputStream out, long size) throws IOException {
        byte[] some = new byte[1 << 16];
        long done = 0;
        for (int n; (n = in.read(some)) > 0; ) {
            out.write(some, 0, n);
            done += n;
            if (size > 0) {
                updating = (int) (done * 100 / size);
            }
        }
        if (done < size) {
            throw new IOException("the download was interrupted");
        }
    }

    private void update() {
        if (playing()) {
            say("Quit the game first.");
            return;
        }
        notice = "";
        updating = 0;
        handler.post(refresh);
        new Thread(() -> {
            try {
                PackageInstaller installer = getPackageManager().getPackageInstaller();
                int id = installer.createSession(new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL));
                try (PackageInstaller.Session session = installer.openSession(id)) {
                    HttpURLConnection connection = open(updateFrom);
                    try (InputStream in = connection.getInputStream(); OutputStream out = session.openWrite("mk8-redux.apk", 0, -1)) {
                        copy(in, out, connection.getContentLengthLong());
                        session.fsync(out);
                    } catch (IOException error) {
                        session.abandon();
                        throw error;
                    }
                    Intent done = new Intent(this, Launcher.class).setAction("installed");
                    session.commit(PendingIntent.getActivity(this, 0, done, PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT).getIntentSender());
                }
            } catch (IOException error) {
                notice = "Update failed: " + error.getMessage();
            }
            updating = -1;
            handler.post(refresh);
        }).start();
    }

    /** The installer asks the player first, through what it sends back. */
    private void installed(Intent intent) {
        int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION && confirm != null) {
            startActivity(confirm);
        } else if (status != PackageInstaller.STATUS_SUCCESS && status != PackageInstaller.STATUS_FAILURE_ABORTED) {
            say("Update failed: " + intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
        }
    }

    // --- installing ---

    private void pick(Intent what, int request) {
        try {
            startActivityForResult(what, request);
        } catch (ActivityNotFoundException error) {
            say("This device has no file picker.");
        }
    }

    private void say(String what) {
        notice = what;
        handler.post(refresh);
    }

    private void pickFolder() {
        if (Environment.isExternalStorageManager()) {
            pick(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK_FOLDER);
            return;
        }
        new AlertDialog.Builder(this).setTitle("File access needed").setMessage("To read a folder, allow MK8 Redux to manage all files, then choose the folder. A .wua file doesn't need this.")
                .setPositiveButton("Settings", (d, w) -> {
                    try {
                        startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())));
                    } catch (ActivityNotFoundException error) {
                        pick(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION), 0);
                    }
                }).setNegativeButton("Cancel", null).show();
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        Uri picked = result == RESULT_OK && data != null ? data.getData() : null;
        if (picked == null) {
            return;
        }
        Intent build = new Intent(this, Builder.class);
        if (request == PICK_FILE) {
            build.setData(picked).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } else {
            // "primary:Games/MK8", or a card's name before the colon
            String[] id = DocumentsContract.getTreeDocumentId(picked).split(":", 2);
            File root = "primary".equals(id[0]) ? Environment.getExternalStorageDirectory() : new File("/storage", id[0]);
            File there = id.length < 2 || id[1].isEmpty() ? root : new File(root, id[1]);
            if (!"com.android.externalstorage.documents".equals(picked.getAuthority()) || !there.isDirectory()) {
                say("That folder can't be read. Choose one in this device's storage or on its SD card.");
                return;
            }
            build.putExtra("folder", there.getPath());
        }
        install(build);
    }

    private void install(Intent build) {
        notice = "";
        Builder.error = null;
        startForegroundService(build);
        handler.postDelayed(refresh, 300);
    }

    private void remove() {
        if (playing()) {
            say("Quit the game first.");
            return;
        }
        notice = "";
        new Thread(() -> {
            Places.delete(new File(Places.home(this), "game"));
            Places.delete(new File(Places.home(this), "shaders"));
            new File(Places.home(this), "engine/from").delete();   // fonts were in there
            handler.post(refresh);
        }).start();
    }

    // --- playing ---

    private boolean playing() {
        for (ActivityManager.RunningAppProcessInfo p : getSystemService(ActivityManager.class).getRunningAppProcesses()) {
            if (p.processName.endsWith(":game")) {
                return true;
            }
        }
        return false;
    }

    private void play(String state) {
        if (!Places.ready(this)) {
            install(new Intent(this, Builder.class));
            return;
        }
        notice = "";
        Builder.error = null;
        startActivity(new Intent(this, Game.class).putExtra("state", state));
    }

    /** From the game, as it ends: start it again, with a saved state maybe, or say that it failed. */
    private void again(Intent intent) {
        setIntent(new Intent());
        if (intent.getBooleanExtra("failed", false)) {
            say("The game stopped because of an error. The log is log.txt in Android/data/" + getPackageName() + "/files.");
        }
        if (intent.getBooleanExtra("again", false)) {
            String state = intent.getStringExtra("state");
            handler.post(new Runnable() {
                private int left = 100;

                @Override
                public void run() {            // its process has to be gone: the new one takes its place in memory
                    if (playing() && left-- > 0) {
                        handler.postDelayed(this, 50);
                    } else {
                        play(state);
                    }
                }
            });
        }
    }
}
