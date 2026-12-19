package com.ogsr.online;

import android.util.Log;

import java.io.BufferedWriter;
import java.io.File;
import java.io.FileWriter;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

public final class AppLog {
    private static final String TAG = "ogsr_app";
    private static final Object LOCK = new Object();
    private static File sLogFile;

    private AppLog() {}

    public static void init(File dir) {
        synchronized (LOCK) {
            if (dir != null) {
                File logsDir = new File(dir, "_appdata_/logs");
                if (!logsDir.exists()) logsDir.mkdirs();
                sLogFile = new File(logsDir, "ogsr_android_launcher.log");
            }
        }
    }

    public static void i(String section, String msg) {
        Log.i(TAG, "[" + section + "] " + msg);
        append("I", section, msg);
    }

    public static void w(String section, String msg) {
        Log.w(TAG, "[" + section + "] " + msg);
        append("W", section, msg);
    }

    public static void e(String section, String msg, Throwable t) {
        Log.e(TAG, "[" + section + "] " + msg, t);
        if (t != null) {
            StringWriter sw = new StringWriter();
            t.printStackTrace(new PrintWriter(sw));
            append("E", section, msg + "\n" + sw);
        } else {
            append("E", section, msg);
        }
    }

    private static void append(String lvl, String section, String msg) {
        synchronized (LOCK) {
            if (sLogFile == null) return;
            try (BufferedWriter bw = new BufferedWriter(new FileWriter(sLogFile, true))) {
                String ts = new SimpleDateFormat("HH:mm:ss.SSS", Locale.US).format(new Date());
                bw.write(ts + " " + lvl + "/" + section + ": " + msg + "\n");
            } catch (Throwable ignored) {}
        }
    }
}
