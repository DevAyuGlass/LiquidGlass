package de.robv.android.xposed;
public final class XposedHelpers {
    private XposedHelpers() { }
    public static Class<?> findClassIfExists(String name, ClassLoader cl) { throw new RuntimeException("stub"); }
    public static XC_MethodHook.Unhook findAndHookMethod(Class<?> c, String name, Object... typesAndCb) { throw new RuntimeException("stub"); }
    public static XC_MethodHook.Unhook findAndHookMethod(String cls, ClassLoader cl, String name, Object... typesAndCb) { throw new RuntimeException("stub"); }
    public static Object getObjectField(Object o, String field) { throw new RuntimeException("stub"); }
    public static Object callMethod(Object o, String name, Object... args) { throw new RuntimeException("stub"); }
}
