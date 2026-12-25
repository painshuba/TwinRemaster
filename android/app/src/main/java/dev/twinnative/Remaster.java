package dev.twinnative;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.zip.Deflater;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/**
 * How a game looks, and the one file that holds a remastered game: a .twinhd is a .zip with game.nds, remaster.txt, the
 * textures as PNG and the save. A texture can be repainted in any picture editor and put back under its name.
 */
final class Remaster {
    static final String ROM = "game.nds";
    private static final String LOOK = "remaster.txt", SAVE = "game.sav", TEXTURES = "textures/";
    private static final long MOST = 4L << 30;      // unpacked: a damaged or hostile file must not fill the storage

    boolean on = true, smooth2d = false, shading = true, shadows = true, round = true, wide = true, swap = false;
    private String more = "";       // lines of the player's own, such as sun=-0.6,0.4,0.7 (right, up, towards the player) or shadow=0.4
    int size = 2, textures = 2;

    static Remaster of(Game g) {
        Remaster r = new Remaster();
        try {
            if (g.look().isFile()) for (String l : Files.readAllLines(g.look().toPath())) {
                String[] p = l.split("=", 2);
                if (p.length < 2) continue;
                String v = p[1].trim();
                switch (p[0].trim()) {
                    case "picture": r.on = !v.equals("original"); break;
                    case "size": r.size = v.equals("4") ? 4 : v.equals("3") ? 3 : 2; break;
                    case "textures": r.textures = v.equals("original") ? 0 : v.equals("smooth") ? 1 : 2; break;
                    case "rounded2d": r.smooth2d = v.equals("yes"); break;     /* "smooth2d" of older versions was on without being asked for */
                    case "shading": r.shading = !v.equals("no"); break;
                    case "shadows": r.shadows = !v.equals("no"); break;
                    case "round": r.round = !v.equals("no"); break;
                    case "wide": r.wide = !v.equals("no"); break;
                    case "swap": r.swap = v.equals("yes"); break;
                    case "sun": case "shadow": if (v.length() < 60) r.more += p[0].trim() + "=" + v + "\n"; break;
                    default: break;
                }
            }
        } catch (IOException | RuntimeException ignored) { }
        return r;
    }

    private String text() {
        return "picture=" + (on ? "remastered" : "original") + "\nsize=" + size + "\ntextures=" + new String[]{"original", "smooth", "painted"}[textures] + "\nrounded2d=" + yes(smooth2d)
            + "\nshading=" + yes(shading) + "\nshadows=" + yes(shadows) + "\nround=" + yes(round) + "\nwide=" + yes(wide) + "\nswap=" + yes(swap) + "\n" + more;
    }

    private static String yes(boolean b) { return b ? "yes" : "no"; }

    void store(Game g) throws IOException { Files.write(g.look().toPath(), text().getBytes(StandardCharsets.UTF_8)); }
    void show() { Native.picture(text()); }

    /** Version 0.2 named textures in another way: what it made is of no use any more. The player's own, without an ending, stay. */
    static void tidy(Game g) {
        File done = new File(g.textures(), "names-2");
        if (done.isFile()) return;
        File[] old = g.textures().listFiles((d, n) -> isTexture(n) && n.contains("-"));
        if (old != null) for (File f : old) f.delete();
        try { Files.write(done.toPath(), new byte[0]); } catch (IOException ignored) { }
    }

    /** Writes the .twinhd; how many textures are in it. */
    static int pack(Game g, OutputStream to) throws IOException {
        int n = 0;
        try (ZipOutputStream z = new ZipOutputStream(new java.io.BufferedOutputStream(to, 1 << 16))) {
            z.setLevel(Deflater.BEST_SPEED);
            put(z, ROM, g.rom());               // first: Game.add takes it before the rest
            z.putNextEntry(new ZipEntry(LOOK));
            z.write(of(g).text().getBytes(StandardCharsets.UTF_8));
            z.closeEntry();
            if (g.save().isFile()) put(z, SAVE, g.save());
            File[] all = g.textures().listFiles((d, name) -> isTexture(name));
            if (all != null) for (File f : all) { put(z, TEXTURES + f.getName(), f); n++; }
        }
        return n;
    }

    private static void put(ZipOutputStream z, String name, File f) throws IOException {
        z.putNextEntry(new ZipEntry(name));
        try (InputStream in = Game.open(f)) { Game.copy(in, z); }
        z.closeEntry();
    }

    private static boolean isTexture(String name) { return name.matches("[0-9a-f]{16}(-smooth|-painted)?\\.png"); }

    /** What follows the game in a .twinhd. Only names known here are written, so nothing can land outside the game's folder. */
    static void unpack(Game g, ZipInputStream z) throws IOException {
        long left = MOST;
        byte[] b = new byte[1 << 16];
        for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
            String name = e.getName();
            File to = null;
            if (name.equals(LOOK)) to = g.look();
            else if (name.equals(SAVE) && !g.save().isFile()) to = g.save();        // a save already here stays
            else if (name.startsWith(TEXTURES) && isTexture(name.substring(TEXTURES.length()))) {
                if (!g.textures().isDirectory() && !g.textures().mkdirs()) throw new IOException("no storage for the textures");
                to = new File(g.textures(), name.substring(TEXTURES.length()));
            }
            if (to == null) continue;
            File tmp = new File(g.dir, "unpack.tmp");
            try {
                try (OutputStream o = new FileOutputStream(tmp)) {
                    for (int n; (n = z.read(b)) > 0; ) { if ((left -= n) < 0) throw new IOException("the file is too large"); o.write(b, 0, n); }
                }
                Files.move(tmp.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING);
            } finally { Files.deleteIfExists(tmp.toPath()); }
        }
    }
}
