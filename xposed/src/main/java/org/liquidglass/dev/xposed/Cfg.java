package org.liquidglass.dev.xposed;

import android.app.Application;
import android.content.Context;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.Log;
import de.robv.android.xposed.XposedBridge;
import java.util.Arrays;

/**
 * Config lives in one Settings.Global string, readable from any process without SELinux tricks:
 *   su -c 'settings put global lg_cfg "blur=1.6;rim=1.0;discover=0"'
 * Keys: enabled, blur, rim, rimdp, radius, max, discover, targets (comma-separated class-name parts).
 */
final class Cfg {
    static final String TAG = "org.liquidglass.dev.xposed";
    static final String KEY = "lg_cfg";
    private static final String[] PKGS = { "com.android.systemui", "org.lineageos.trebuchet", "com.android.launcher3" };
    private static final String[] DEF_TARGETS = { "QSTileViewImpl", "ExpandableNotificationRow", "Hotseat", "FolderIcon" };

    static volatile boolean enabled = true, discover = true;
    static volatile float blur = 1.3f, rim = 1.0f, rimDp = 1.6f, radiusDp = 24f;
    static volatile int max = 48;
    static volatile String[] targets = DEF_TARGETS;

    private static long last;
    private static String lastRaw = "\u0000";
    private static Context ctx;

    static boolean isTargetPackage(String p) { for (String s : PKGS) if (s.equals(p)) return true; return false; }
    static boolean matches(String cls) { for (String t : targets) if (cls.contains(t)) return true; return false; }
    static int scaleBlur(int r) {
        int v = Math.round(r * blur);
        return Math.max(0, Math.min(v, Math.max(r, 200)));
    }

    static void i(String m) { Log.i(TAG, m); }
    static void k(String m) { Log.i(TAG, m); try { XposedBridge.log(TAG + ": " + m); } catch (Throwable ignore) { } }
    static void e(String m, Throwable t) {
        Log.e(TAG, m, t);
        try { XposedBridge.log(TAG + ": " + m + ": " + t); } catch (Throwable ignore) { }
    }

    private static Context ctx() {
        if (ctx != null) return ctx;
        try {
            Object app = Class.forName("android.app.ActivityThread").getMethod("currentApplication").invoke(null);
            if (app instanceof Application) ctx = (Application) app;
        } catch (Throwable ignore) { }
        return ctx;
    }

    /** Cheap: at most one Settings read per 2 s. */
    static void reload(Context c) {
        long now = SystemClock.uptimeMillis();
        if (now - last < 2000) return;
        last = now;
        if (c == null) c = ctx();
        if (c == null) return;
        String s = null;
        try { s = Settings.Global.getString(c.getContentResolver(), KEY); } catch (Throwable t) { e("read config", t); }
        if (s == null ? lastRaw == null : s.equals(lastRaw)) return;
        lastRaw = s;
        parse(s);
        Glass.clearCache();
        i("config " + (s == null ? "(defaults)" : s) + " -> enabled=" + enabled + " blur=" + blur + " rim=" + rim
            + " max=" + max + " discover=" + discover + " targets=" + Arrays.toString(targets));
    }

    private static void parse(String s) {
        boolean en = true, dis = true; float b = 1.3f, r = 1.0f, rd = 1.6f, rad = 24f; int mx = 48; String[] t = DEF_TARGETS;
        if (s != null) {
            for (String kv : s.split(";")) {
                int i = kv.indexOf('=');
                if (i <= 0) continue;
                String k = kv.substring(0, i).trim(), v = kv.substring(i + 1).trim();
                try {
                    switch (k) {
                        case "enabled":  en = !v.equals("0"); break;
                        case "discover": dis = !v.equals("0"); break;
                        case "blur":     b = Float.parseFloat(v); break;
                        case "rim":      r = Float.parseFloat(v); break;
                        case "rimdp":    rd = Float.parseFloat(v); break;
                        case "radius":   rad = Float.parseFloat(v); break;
                        case "max":      mx = Integer.parseInt(v); break;
                        case "targets":  if (!v.isEmpty()) t = v.split(","); break;
                        default: break;
                    }
                } catch (Exception ignore) { }
            }
        }
        enabled = en; discover = dis; blur = b; rim = r; rimDp = rd; radiusDp = rad; max = mx; targets = t;
    }
}
