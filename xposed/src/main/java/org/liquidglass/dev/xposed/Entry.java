package org.liquidglass.dev.xposed;

import android.os.Build;
import android.view.View;
import de.robv.android.xposed.IXposedHookLoadPackage;
import de.robv.android.xposed.XC_MethodHook;
import de.robv.android.xposed.XposedBridge;
import de.robv.android.xposed.XposedHelpers;
import de.robv.android.xposed.callbacks.XC_LoadPackage;
import java.util.Set;

/**
 * org.liquidglass.dev.xposed — LSPosed module (classic API).
 *  1) Scales every compositor blur request made by SystemUI/launcher (class-name independent).
 *  2) Adds a GPU glass rim to views whose class name matches the target list.
 * Logs: adb logcat -s org.liquidglass.dev.xposed
 */
public class Entry implements IXposedHookLoadPackage {

    @Override
    public void handleLoadPackage(XC_LoadPackage.LoadPackageParam p) {
        if (!Cfg.isTargetPackage(p.packageName) || !p.packageName.equals(p.processName)) return;
        Cfg.k("loaded into " + p.packageName + ", Android API " + Build.VERSION.SDK_INT + ", " + Build.FINGERPRINT);
        try { hookBlur(); } catch (Throwable t) { Cfg.e("hookBlur failed", t); }
        try { hookViews(); } catch (Throwable t) { Cfg.e("hookViews failed", t); }
    }

    private static void scaleArg(XC_MethodHook.MethodHookParam p, int idx) {
        if (!Cfg.enabled || p.args == null || p.args.length <= idx) return;
        Object a = p.args[idx];
        if (a instanceof Integer) {
            int r = (Integer) a;
            if (r > 0) p.args[idx] = Cfg.scaleBlur(r);
        }
    }

    private static void hookBlurIn(String cls, final int argIdx) {
        Class<?> c = XposedHelpers.findClassIfExists(cls, null);
        if (c == null) { Cfg.k("blur hook: class not found " + cls); return; }
        Set<?> s = XposedBridge.hookAllMethods(c, "setBackgroundBlurRadius", new XC_MethodHook() {
            @Override protected void beforeHookedMethod(MethodHookParam param) { scaleArg(param, argIdx); }
        });
        Cfg.k("blur hook " + cls + ".setBackgroundBlurRadius: " + (s == null ? 0 : s.size()) + " method(s)");
    }

    private static void hookBlur() {
        // SystemUI's shade/scrim blur goes through here (BlurUtils -> Transaction)
        hookBlurIn("android.view.SurfaceControl$Transaction", 1);
        // Dialog/window-level blur (volume, power menu, ...)
        hookBlurIn("com.android.internal.policy.PhoneWindow", 0);
        hookBlurIn("android.view.Window", 0);
    }

    private static void hookViews() {
        XposedHelpers.findAndHookMethod(View.class, "onAttachedToWindow", new XC_MethodHook() {
            @Override protected void afterHookedMethod(MethodHookParam param) {
                Glass.onAttach((View) param.thisObject);
            }
        });
        Cfg.k("view hook installed (View.onAttachedToWindow)");
    }
}
