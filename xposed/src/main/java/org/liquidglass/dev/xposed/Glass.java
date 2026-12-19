package org.liquidglass.dev.xposed;

import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.RuntimeShader;
import android.graphics.drawable.Drawable;
import android.view.View;
import android.view.ViewOutlineProvider;
import java.util.Collections;
import java.util.Map;
import java.util.Set;
import java.util.WeakHashMap;
import java.util.concurrent.ConcurrentHashMap;

/** Decorates matching views with a GPU-drawn glass rim (AGSL) via ViewOverlay. No backdrop access needed. */
final class Glass {
    private static final Map<Class<?>, Boolean> CACHE = new ConcurrentHashMap<>();
    private static final Set<String> SEEN = Collections.newSetFromMap(new ConcurrentHashMap<String, Boolean>());
    private static final WeakHashMap<View, GlassDrawable> DONE = new WeakHashMap<>();
    private static volatile boolean shaderBroken, capLogged;

    static void clearCache() { CACHE.clear(); }

    static void onAttach(View v) {
        try {
            Cfg.reload(v.getContext());
            if (!Cfg.enabled || shaderBroken) return;
            Class<?> c = v.getClass();
            Boolean m = CACHE.get(c);
            if (m == null) {
                String n = c.getName();
                m = Cfg.matches(n);
                CACHE.put(c, m);
                if ((Cfg.discover || m) && SEEN.add(n)) {
                    Cfg.i((m ? "MATCH " : "seen  ") + n + "  [" + v.getContext().getPackageName() + "]");
                }
            }
            if (!m) return;
            synchronized (DONE) {
                if (DONE.containsKey(v)) return;
                if (DONE.size() >= Cfg.max) {
                    if (!capLogged) { capLogged = true; Cfg.k("decorated-view cap reached (" + Cfg.max + ")"); }
                    return;
                }
                GlassDrawable d;
                try { d = new GlassDrawable(v); }
                catch (Throwable t) { shaderBroken = true; Cfg.e("AGSL shader failed, glass disabled", t); return; }
                DONE.put(v, d);
                v.getOverlay().add(d);
                v.addOnLayoutChangeListener(d);
                d.update();
            }
        } catch (Throwable t) {
            Cfg.e("onAttach", t);
        }
    }

    private static final String AGSL =
        "uniform float2 size;\n" +
        "uniform float radius;\n" +
        "uniform float strength;\n" +
        "uniform float rimPx;\n" +
        "uniform float2 light;\n" +
        "half4 main(float2 fc) {\n" +
        "  float2 p = fc - 0.5 * size;\n" +
        "  float2 q = abs(p) - 0.5 * size + radius;\n" +
        "  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;\n" +
        "  float cov = clamp(0.5 - d, 0.0, 1.0);\n" +
        "  if (cov <= 0.0) return half4(0.0);\n" +
        "  float2 g = (q.x > 0.0 || q.y > 0.0) ? normalize(max(q, 0.0)) : (q.x > q.y ? float2(1.0, 0.0) : float2(0.0, 1.0));\n" +
        "  float2 n = g * sign(p);\n" +
        "  float nl = dot(n, light);\n" +
        "  float rim = 1.0 - smoothstep(0.0, rimPx, -d);\n" +
        "  float lit = 0.3 + 0.7 * nl * nl;\n" +
        "  float glow = pow(1.0 - clamp(-d / (radius + 8.0), 0.0, 1.0), 4.0) * 0.12;\n" +
        "  float a = clamp((rim * lit * 0.9 + glow) * strength, 0.0, 1.0) * cov;\n" +
        "  half3 tint = half3(clamp(1.0 + 0.15 * nl, 0.0, 1.0), 1.0, clamp(1.0 - 0.15 * nl, 0.0, 1.0));\n" +
        "  half ha = half(a);\n" +
        "  return half4(tint * ha, ha);\n" +
        "}\n";

    static final class GlassDrawable extends Drawable implements View.OnLayoutChangeListener {
        private final View host;
        private final RuntimeShader sh = new RuntimeShader(AGSL);
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private int w, h;

        GlassDrawable(View host) { this.host = host; paint.setShader(sh); }

        void update() {
            int ww = host.getWidth(), hh = host.getHeight();
            float dp = host.getResources().getDisplayMetrics().density;
            if (ww < 24 * dp || hh < 24 * dp) { w = h = 0; invalidateSelf(); return; }
            float r = radiusOf(ww, hh, dp);
            sh.setFloatUniform("size", ww, hh);
            sh.setFloatUniform("radius", r);
            sh.setFloatUniform("strength", Cfg.rim);
            sh.setFloatUniform("rimPx", Math.max(1f, Cfg.rimDp * dp));
            sh.setFloatUniform("light", -0.507f, -0.862f); // light from top-left (screen y points down)
            setBounds(0, 0, ww, hh);
            w = ww; h = hh;
            invalidateSelf();
        }

        private float radiusOf(int ww, int hh, float dp) {
            float r = -1f;
            try {
                ViewOutlineProvider p = host.getOutlineProvider();
                if (p != null) { Outline o = new Outline(); p.getOutline(host, o); r = o.getRadius(); }
            } catch (Throwable ignore) { }
            if (r <= 0f) r = Cfg.radiusDp * dp;
            return Math.min(r, Math.min(ww, hh) * 0.5f);
        }

        @Override public void onLayoutChange(View v, int l, int t, int r, int b, int oL, int oT, int oR, int oB) {
            if ((r - l) != (oR - oL) || (b - t) != (oB - oT)) update();
        }
        @Override public void draw(Canvas c) { if (w > 0 && h > 0 && c.isHardwareAccelerated()) c.drawRect(0, 0, w, h, paint); }
        @Override public void setAlpha(int a) { }
        @Override public void setColorFilter(ColorFilter cf) { }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }
}
