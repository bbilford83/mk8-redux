package io.github.mk8redux;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.net.Uri;
import android.os.IBinder;
import android.os.ParcelFileDescriptor;
import android.os.PowerManager;
import android.system.Os;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileWriter;
import java.io.InputStreamReader;
import java.io.Writer;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Installs the game: mk8-redux unpacks it, writes its code and has its shaders made. A notification keeps it running. */
public final class Builder extends Service {
    private static final String CHANNEL = "install";
    private static final int SHOWN = 1;
    private static final Pattern PROGRESS = Pattern.compile("(.+) (\\d+) of (\\d+)");

    /** What Launcher shows. error: of the last time, or null. */
    static volatile boolean busy;
    static volatile String stage = "", error;
    static volatile int percent;
    private static volatile boolean cancelled;
    private static volatile Process process;

    static void cancel() {
        cancelled = true;
        Process running = process;
        if (running != null) {
            running.destroy();
        }
    }

    @Override
    public IBinder onBind(Intent intent) { return null; }

    @Override
    public int onStartCommand(Intent intent, int flags, int id) {
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL, "Installing", NotificationManager.IMPORTANCE_LOW));
        Notification.Builder shown = new Notification.Builder(this, CHANNEL).setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle("Installing the game").setOngoing(true).setOnlyAlertOnce(true)
                .setContentIntent(PendingIntent.getActivity(this, 0, new Intent(this, Launcher.class), PendingIntent.FLAG_IMMUTABLE));
        startForeground(SHOWN, shown.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        if (busy) {
            return START_NOT_STICKY;
        }
        busy = true;
        cancelled = false;
        error = null;
        stage = "Starting";
        percent = 0;
        Uri file = intent == null ? null : intent.getData();
        String folder = intent == null ? null : intent.getStringExtra("folder");
        PowerManager.WakeLock awake = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "mk8redux:install");
        awake.acquire(3 * 60 * 60 * 1000L);
        new Thread(() -> {
            String problem;
            try {
                problem = run(file, folder, manager, shown);
            } catch (Exception failure) {
                problem = "Installation failed. " + failure.getMessage();
            }
            error = cancelled ? null : problem;
            boolean good = problem == null;
            stopForeground(STOP_FOREGROUND_REMOVE);
            if (!cancelled) {
                manager.notify(SHOWN + 1, new Notification.Builder(this, CHANNEL).setSmallIcon(android.R.drawable.stat_sys_download_done).setAutoCancel(true)
                        .setContentTitle(good ? "The game is ready" : "Installation failed").setContentText(good ? "" : problem)
                        .setContentIntent(PendingIntent.getActivity(this, 0, new Intent(this, Launcher.class), PendingIntent.FLAG_IMMUTABLE)).build());
            }
            awake.release();
            process = null;
            busy = false;
            stopSelf();
        }, "install").start();
        return START_NOT_STICKY;
    }

    /** What went wrong, or null. Neither file nor folder: only what an update needs, from what is installed. */
    private String run(Uri file, String folder, NotificationManager manager, Notification.Builder shown) throws Exception {
        Places.engine(this);
        String game = file != null ? "-" : folder != null ? folder : "game", problem = null, last = "";
        // A picked file can't be opened by a path. The program gets it as its input instead, which it can also seek in.
        ParcelFileDescriptor picked = file == null ? null : getContentResolver().openFileDescriptor(file, "r");
        try (Writer log = new FileWriter(new File(Places.shared(this), "install-log.txt"))) {
            if (picked != null) {
                if (picked.getStatSize() <= 0) {
                    return "The file can't be read from there. Copy it to this device and try again.";
                }
                Os.dup2(picked.getFileDescriptor(), 0);
            }
            ProcessBuilder start = new ProcessBuilder(Places.program(this, "mk8-redux").getPath(), "make", game, Places.home(this).getPath()).redirectErrorStream(true);
            if (picked != null) {
                start.redirectInput(ProcessBuilder.Redirect.INHERIT);
            }
            Process running = start.start();
            process = running;
            if (cancelled) {
                running.destroy();
            }
            long told = 0;
            boolean done = false;
            try (BufferedReader lines = new BufferedReader(new InputStreamReader(running.getInputStream()))) {
                for (String line; (line = lines.readLine()) != null;) {
                    Matcher at = PROGRESS.matcher(line);
                    if (line.startsWith("== failed ")) {
                        problem = line.substring(10);
                    } else if (line.equals("== done")) {
                        done = true;
                    } else if (line.startsWith("== ")) {
                        stage = line.substring(3);
                        percent = 0;
                    } else if (at.matches() && at.group(1).equals(stage)) {
                        long all = Long.parseLong(at.group(3));
                        percent = all == 0 ? 0 : (int) (Long.parseLong(at.group(2)) * 100 / all);
                        if (System.currentTimeMillis() - told > 1000) {
                            told = System.currentTimeMillis();
                            manager.notify(SHOWN, shown.setContentText(stage).setProgress(100, percent, false).build());
                        }
                        continue;
                    } else if (!line.isEmpty()) {
                        last = line;
                    }
                    log.write(line + "\n");
                    log.flush();
                }
            }
            int code = running.waitFor();
            return done && code == 0 ? null : problem != null ? problem : "Installation failed. " + last;
        } finally {
            if (picked != null) {
                picked.close();
                try (ParcelFileDescriptor none = ParcelFileDescriptor.open(new File("/dev/null"), ParcelFileDescriptor.MODE_READ_ONLY)) {
                    Os.dup2(none.getFileDescriptor(), 0);
                }
            }
        }
    }
}
