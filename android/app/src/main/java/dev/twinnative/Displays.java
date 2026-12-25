package dev.twinnative;

import android.app.Activity;
import android.hardware.display.DisplayManager;
import android.view.Display;
import java.util.LinkedHashMap;
import java.util.Map;

/** Finds the handheld's other built-in screen. */
final class Displays {
    private Displays() {}
    private static final int BUILT_IN = 1;      // Display.TYPE_INTERNAL, which the public API leaves out

    /**
     * The screen the game's activity is not on, or null when there is only one. A TV, a cast, a screen recorder and other apps' virtual displays are
     * listed too and must not take the bottom screen: only built-in displays count. The AYN Thor lists its second screen only among the presentation
     * displays; its relative the Odin 2 has a hidden built-in display that only copies the main one, told by its equal name and size.
     */
    static Display second(Activity a, DisplayManager dm) {
        int own = a.getDisplay() != null ? a.getDisplay().getDisplayId() : Display.DEFAULT_DISPLAY;
        Display main = dm.getDisplay(Display.DEFAULT_DISPLAY);
        if (own != Display.DEFAULT_DISPLAY) return main;        // started on the lower screen
        Map<Integer, Display> all = new LinkedHashMap<>();
        for (Display d : dm.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION)) all.put(d.getDisplayId(), d);
        for (Display d : dm.getDisplays()) all.put(d.getDisplayId(), d);
        for (Display d : all.values()) {
            if (d.getDisplayId() == own || !d.isValid() || d.getState() == Display.STATE_OFF || type(d) != BUILT_IN) continue;
            if (main != null && String.valueOf(d.getName()).equals(main.getName()) && same(d.getMode(), main.getMode())) continue;
            return d;
        }
        return null;
    }

    private static boolean same(Display.Mode a, Display.Mode b) {
        return a != null && b != null && a.getPhysicalWidth() == b.getPhysicalWidth() && a.getPhysicalHeight() == b.getPhysicalHeight();
    }

    /** Hidden but callable since Android 4.2. If a version ever takes it away, a presentation display that is not private is taken for built in. */
    private static int type(Display d) {
        try { return (Integer) Display.class.getMethod("getType").invoke(d); }
        catch (ReflectiveOperationException | RuntimeException e) { return (d.getFlags() & Display.FLAG_PRESENTATION) != 0 && (d.getFlags() & Display.FLAG_PRIVATE) == 0 ? BUILT_IN : 0; }
    }

    /** One line about each display, for the log. */
    static String describe(DisplayManager dm) {
        StringBuilder s = new StringBuilder();
        Map<Integer, Display> all = new LinkedHashMap<>();
        for (Display d : dm.getDisplays()) all.put(d.getDisplayId(), d);
        for (Display d : dm.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION)) all.put(d.getDisplayId(), d);
        for (Display d : all.values()) {
            Display.Mode m = d.getMode();
            s.append(" [").append(d.getDisplayId()).append(' ').append(d.getName()).append(' ').append(m.getPhysicalWidth()).append('x').append(m.getPhysicalHeight())
                .append('@').append(Math.round(m.getRefreshRate())).append(" type ").append(type(d)).append(']');
        }
        return s.toString();
    }
}
