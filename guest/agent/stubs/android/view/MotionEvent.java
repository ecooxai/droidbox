package android.view; public class MotionEvent extends InputEvent {
  public static class PointerProperties { public int id, toolType; }
  public static class PointerCoords { public float x, y, pressure, size; public native void setAxisValue(int axis, float v); }
  public static native MotionEvent obtain(long down, long time, int action, int count, PointerProperties[] p, PointerCoords[] c,
      int meta, int buttons, float xp, float yp, int device, int edge, int source, int flags);
  public native void recycle(); }
