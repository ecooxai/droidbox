package com.android.server;

public abstract class SystemService {
    public SystemService(android.content.Context c) {}
    public abstract void onStart();
    public void onBootPhase(int phase) {}
    public final android.content.Context getContext() { return null; }
}
