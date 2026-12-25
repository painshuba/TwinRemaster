package dev.twinnative;

import android.content.Context;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

/** One DS screen: as large as fits at 4:3, or all there is when the graphics chip draws, which then centres the picture in it. The bottom one is touched. */
final class ScreenView extends SurfaceView implements SurfaceHolder.Callback {
    private int screen;
    private boolean ready;

    ScreenView(Context c, int screen) {
        super(c);
        this.screen = screen;
        getHolder().addCallback(this);
    }

    /** Shows the other screen here. Clear both views' screens first (show(-1)), then set them. */
    void show(int s) {
        if (ready && screen >= 0) Native.setSurface(screen, null);
        screen = s;
        if (ready && screen >= 0) Native.setSurface(screen, getHolder().getSurface());
    }

    @Override protected void onMeasure(int w, int h) {
        int mw = MeasureSpec.getSize(w), mh = MeasureSpec.getSize(h);
        if (Native.graphicsChip()) { setMeasuredDimension(mw, mh); return; }
        int sw = Math.min(mw, mh * 4 / 3);
        setMeasuredDimension(sw, sw * 3 / 4);
    }

    @Override public void surfaceCreated(SurfaceHolder h) { ready = true; if (screen >= 0) Native.setSurface(screen, h.getSurface()); }
    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int ht) {}
    @Override public void surfaceDestroyed(SurfaceHolder h) { ready = false; if (screen >= 0) Native.setSurface(screen, null); }

    @Override public boolean onTouchEvent(MotionEvent e) {
        if (screen != 1) return false;
        int a = e.getActionMasked();
        boolean down = a != MotionEvent.ACTION_UP && a != MotionEvent.ACTION_CANCEL;
        // the DS's 256 x 192 in the middle of the view, as large as fits; a touch beside it counts at its edge
        float w = Math.max(1, getWidth()), h = Math.max(1, getHeight()), k = Math.min(w / 256, h / 192);
        Native.touch(down, (int) Math.floor((e.getX() - w / 2) / k + 128), (int) Math.floor((e.getY() - h / 2) / k + 96));
        return true;
    }
}
