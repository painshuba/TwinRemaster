package dev.twinnative;

import android.view.Surface;

/** The compiler and the machine, in C: app/src/main/cpp/host.c. */
final class Native {
    static { System.loadLibrary("twinnative"); }
    private Native() {}

    static native String build(String rom, String pack, String learned);
    static native String start(String rom, String pack, String save, String saveType, String learned, String log, String about);
    static native void setSurface(int screen, Surface surface);
    static native void keys(int mask);
    static native void touch(boolean down, int x, int y);
    static native void picture(String look);
    static native boolean graphicsChip();
    static native void textureDir(String dir);
    static native void fastForward(boolean on);
    static native void mute(boolean on);
    static native void pause(boolean on);
    static native void stop();
    static native String stats();
}
