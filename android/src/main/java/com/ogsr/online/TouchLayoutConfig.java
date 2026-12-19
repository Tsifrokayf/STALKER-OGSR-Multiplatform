package com.ogsr.online;

import android.content.Context;
import android.content.SharedPreferences;

import java.util.HashMap;
import java.util.Map;

/**
 * Persists custom touch overlay button positions (normalized 0..1 screen coordinates),
 * scale, opacity, and look sensitivity.
 */
public final class TouchLayoutConfig {
    private static final String PREFS = "ogsr_touch_layout";

    public static final class ControlPos {
        public float nx;
        public float ny;
        public float scale;

        public ControlPos(float nx, float ny, float scale) {
            this.nx = nx;
            this.ny = ny;
            this.scale = scale;
        }
    }

    private TouchLayoutConfig() {}

    public static Map<String, ControlPos> defaults() {
        Map<String, ControlPos> m = new HashMap<>();
        m.put("stick",    new ControlPos(0.14f, 0.72f, 1.0f));
        m.put("fire",     new ControlPos(0.87f, 0.68f, 1.25f));
        m.put("aim",      new ControlPos(0.76f, 0.74f, 1.0f));
        m.put("reload",   new ControlPos(0.89f, 0.45f, 0.9f));
        m.put("use",      new ControlPos(0.76f, 0.50f, 0.95f));
        m.put("jump",     new ControlPos(0.92f, 0.85f, 0.9f));
        m.put("crouch",   new ControlPos(0.66f, 0.84f, 0.88f));
        m.put("sprint",   new ControlPos(0.14f, 0.44f, 0.85f));
        m.put("inv",      new ControlPos(0.84f, 0.10f, 0.82f));
        m.put("pda",      new ControlPos(0.75f, 0.10f, 0.82f));
        m.put("esc",      new ControlPos(0.93f, 0.10f, 0.82f));
        m.put("torch",    new ControlPos(0.66f, 0.10f, 0.78f));
        m.put("wpn1",     new ControlPos(0.36f, 0.90f, 0.76f));
        m.put("wpn2",     new ControlPos(0.44f, 0.90f, 0.76f));
        m.put("wpn3",     new ControlPos(0.52f, 0.90f, 0.76f));
        m.put("lean_l",   new ControlPos(0.27f, 0.22f, 0.75f));
        m.put("lean_r",   new ControlPos(0.35f, 0.22f, 0.75f));
        m.put("qsave",    new ControlPos(0.55f, 0.10f, 0.72f));
        return m;
    }

    public static Map<String, ControlPos> load(Context ctx) {
        SharedPreferences sp = ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        Map<String, ControlPos> map = defaults();
        for (Map.Entry<String, ControlPos> e : map.entrySet()) {
            String id = e.getKey();
            ControlPos d = e.getValue();
            float nx = sp.getFloat("x_" + id, d.nx);
            float ny = sp.getFloat("y_" + id, d.ny);
            float sc = sp.getFloat("s_" + id, d.scale);
            e.setValue(new ControlPos(nx, ny, sc));
        }
        return map;
    }

    public static void save(Context ctx, Map<String, ControlPos> map) {
        SharedPreferences.Editor ed = ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit();
        for (Map.Entry<String, ControlPos> e : map.entrySet()) {
            String id = e.getKey();
            ControlPos p = e.getValue();
            ed.putFloat("x_" + id, p.nx);
            ed.putFloat("y_" + id, p.ny);
            ed.putFloat("s_" + id, p.scale);
        }
        ed.apply();
    }

    public static void reset(Context ctx) {
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().clear().apply();
    }

    public static float getOpacity(Context ctx) {
        return ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getFloat("opacity", 0.65f);
    }

    public static void setOpacity(Context ctx, float opacity) {
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putFloat("opacity", opacity).apply();
    }

    public static float getLookSens(Context ctx) {
        return ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getFloat("look_sens", 1.2f);
    }

    public static void setLookSens(Context ctx, float sens) {
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putFloat("look_sens", sens).apply();
    }
}
