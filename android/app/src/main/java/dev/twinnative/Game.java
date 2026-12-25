package dev.twinnative;

import android.content.Context;
import android.graphics.Bitmap;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** One game's folder in the app's private storage: the ROM, its compiled code, the save and what was learned about it. */
final class Game {
    final File dir;
    String title = "", code = "";
    Bitmap icon;

    Game(File dir) { this.dir = dir; }

    File rom() { return new File(dir, "game.nds"); }
    File pack() { return new File(dir, "game.twp"); }
    File save() { return new File(dir, "game.sav"); }
    File saveType() { return new File(dir, "savetype.txt"); }
    File missed() { return new File(dir, "missed.txt"); }       // written while playing
    File learned() { return new File(dir, "learned.txt"); }     // every address ever missed, once
    File textures() { return new File(dir, "textures"); }      // the remastered ones, PNG
    File look() { return new File(dir, "remaster.txt"); }
    File log() { return new File(dir, "log.txt"); }

    File lastLog() { return new File(dir, "log-before.txt"); }  // the run before: the one that crashed, once the game was started again
    File kept() { return new File(dir, "saves"); }
    private static final int KEEP = 15;

    /** Earlier saves, newest first; the names are their times. */
    List<File> keptSaves() {
        File[] fs = kept().listFiles((d, n) -> n.endsWith(".sav"));
        List<File> out = new ArrayList<>(fs == null ? List.of() : java.util.Arrays.asList(fs));
        out.sort((a, b) -> b.getName().compareTo(a.getName()));
        return out;
    }

    /** Keeps a copy of the save when it changed since the last copy. Called before anything that could harm it: a run, an import, a restore. */
    void keepSave() throws IOException {
        if (!save().isFile()) return;
        byte[] now = Files.readAllBytes(save().toPath());
        List<File> have = keptSaves();
        if (!have.isEmpty() && java.util.Arrays.equals(now, Files.readAllBytes(have.get(0).toPath()))) return;
        if (!kept().isDirectory() && !kept().mkdirs()) throw new IOException("no storage for a copy of the save");
        String name = java.time.LocalDateTime.now().format(java.time.format.DateTimeFormatter.ofPattern("yyyy-MM-dd HH.mm.ss", java.util.Locale.ROOT));
        File tmp = new File(kept(), "copy.tmp");
        Files.write(tmp.toPath(), now);
        Files.move(tmp.toPath(), new File(kept(), name + ".sav").toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        have = keptSaves();
        for (int i = KEEP; i < have.size(); i++) Files.deleteIfExists(have.get(i).toPath());
    }

    /** Puts a file in the save's place in one step; the current save is kept first. */
    void replaceSave(InputStream in) throws IOException {
        File tmp = new File(dir, "import.tmp");
        try (OutputStream out = new FileOutputStream(tmp)) { copy(in, out); }
        keepSave();
        Files.move(tmp.toPath(), save().toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    }

    static File root(Context c) { return new File(c.getFilesDir(), "games"); }

    static List<Game> all(Context c) {
        List<Game> out = new ArrayList<>();
        File[] dirs = root(c).listFiles();
        if (dirs != null) for (File d : dirs) {
            Game g = new Game(d);
            if (g.rom().isFile() && g.readBanner()) out.add(g);
        }
        out.sort((a, b) -> a.title.compareToIgnoreCase(b.title));
        return out;
    }

    /** Copies a ROM (or the first .nds in a .zip) in, or a .twinhd file: a game with its remastering. A game already here keeps its save. */
    static Game add(Context c, InputStream in, String name) throws IOException {
        File root = root(c), tmp = new File(root, "adding.tmp");
        if (!root.isDirectory() && !root.mkdirs()) throw new IOException("no storage for games");
        try {
            InputStream src = in;
            ZipInputStream rest = null;
            // a .twinhd is a .zip with the game first; told by its first bytes, as some file pickers give no name
            in = new java.io.BufferedInputStream(in, 1 << 16);
            in.mark(4);
            boolean zip = in.read() == 'P' && in.read() == 'K' && in.read() == 3 && in.read() == 4;
            in.reset();
            src = in;
            if (zip) {
                ZipInputStream z = new ZipInputStream(in);
                ZipEntry e;
                do e = z.getNextEntry(); while (e != null && !e.getName().toLowerCase(java.util.Locale.ROOT).endsWith(".nds"));
                if (e == null) throw new IOException("there is no .nds file in it");
                src = z;
                if (e.getName().equals(Remaster.ROM)) rest = z;
            }
            try (OutputStream o = new FileOutputStream(tmp)) { copy(src, o); }
            byte[] h = new byte[0x160];
            try (RandomAccessFile f = new RandomAccessFile(tmp, "r")) {
                if (f.length() < 0x200) throw new IOException("this is not a DS ROM");
                f.readFully(h);
            }
            if (crc(h, 0x15E) != (h[0x15E] & 0xFF | (h[0x15F] & 0xFF) << 8)) throw new IOException("this is not a DS ROM, or it is damaged");
            StringBuilder id = new StringBuilder();
            for (int i = 12; i < 16; i++) id.append(Character.isLetterOrDigit((char) h[i]) && h[i] > 0 ? (char) h[i] : '_');
            id.append(String.format("-%02x%02x", h[0x15E], h[0x15F]));      // versions and hacks of one game side by side
            Game g = new Game(new File(root, id.toString()));
            if (!g.dir.isDirectory() && !g.dir.mkdirs()) throw new IOException("no storage for the game");
            Files.move(tmp.toPath(), g.rom().toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
            if (rest != null) Remaster.unpack(g, rest);
            return g;
        } finally {
            Files.deleteIfExists(tmp.toPath());
        }
    }

    static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] b = new byte[1 << 16];
        for (int n; (n = in.read(b)) > 0; ) out.write(b, 0, n);
    }

    private static int crc(byte[] d, int n) {
        int c = 0xFFFF;
        for (int i = 0; i < n; i++) { c ^= d[i] & 0xFF; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? c >> 1 ^ 0xA001 : c >> 1; }
        return c;
    }

    /** The title and icon the DS menu shows. */
    private boolean readBanner() {
        try (RandomAccessFile f = new RandomAccessFile(rom(), "r")) {
            byte[] h = new byte[0x200];
            f.readFully(h);
            code = new String(h, 12, 4, StandardCharsets.US_ASCII);
            title = new String(h, 0, 12, StandardCharsets.US_ASCII).replace('\0', ' ').trim();
            long at = (h[0x68] & 0xFFL) | (h[0x69] & 0xFFL) << 8 | (h[0x6A] & 0xFFL) << 16 | (h[0x6B] & 0xFFL) << 24;
            if (at == 0 || at + 0x440 > f.length()) return true;
            byte[] b = new byte[0x440];
            f.seek(at);
            f.readFully(b);
            String t = new String(b, 0x340, 0x100, StandardCharsets.UTF_16LE);
            int end = t.indexOf('\0');
            String[] lines = (end >= 0 ? t.substring(0, end) : t).split("\n");
            // two or three lines: the title, perhaps a subtitle, and the publisher last
            if (lines.length > 0 && !lines[0].trim().isEmpty()) title = lines.length > 2 ? lines[0].trim() + ": " + lines[1].trim() : lines[0].trim();
            int[] pal = new int[16], px = new int[32 * 32];
            for (int i = 0; i < 16; i++) {
                int v = b[0x220 + 2 * i] & 0xFF | (b[0x221 + 2 * i] & 0xFF) << 8;
                pal[i] = i == 0 ? 0 : 0xFF000000 | (v & 31) * 255 / 31 << 16 | (v >> 5 & 31) * 255 / 31 << 8 | (v >> 10 & 31) * 255 / 31;
            }
            for (int i = 0; i < 1024; i++) {        // 4 bits a pixel, in 8x8 tiles
                int v = b[0x20 + i / 2] >> (i % 2 * 4) & 15, tile = i / 64;
                px[(tile / 4 * 8 + i % 64 / 8) * 32 + tile % 4 * 8 + i % 8] = pal[v];
            }
            icon = Bitmap.createBitmap(px, 32, 32, Bitmap.Config.ARGB_8888);
            return true;
        } catch (IOException | RuntimeException e) {
            return !title.isEmpty();
        }
    }

    /** Moves what the last session missed into the learned list; true when there is something new to compile. */
    private boolean learn() throws IOException {
        if (!missed().isFile()) return false;
        Set<String> known = new LinkedHashSet<>();
        if (learned().isFile()) known.addAll(Files.readAllLines(learned().toPath()));
        int before = known.size();
        for (String l : Files.readAllLines(missed().toPath())) if (l.matches("[79] [0-9a-f]{8} [at]")) known.add(l);
        if (known.size() > before) Files.write(learned().toPath(), known);
        Files.deleteIfExists(missed().toPath());
        return known.size() > before;
    }

    /** Compiles the game if it isn't, or if playing it showed more code. The message to show, "!" first when it failed. */
    String build(boolean force) {
        try {
            boolean more = learn();
            if (!force && !more && pack().isFile()) return "";
        } catch (IOException e) {
            if (!force && pack().isFile()) return "";
        }
        return Native.build(rom().getPath(), pack().getPath(), learned().getPath());
    }

    String readSaveType() {
        try { return saveType().isFile() ? new String(Files.readAllBytes(saveType().toPath()), StandardCharsets.US_ASCII).trim() : ""; }
        catch (IOException e) { return ""; }
    }

    void delete() { delete(dir); }
    private static void delete(File f) { File[] fs = f.listFiles(); if (fs != null) for (File x : fs) delete(x); f.delete(); }

    static InputStream open(File f) throws IOException { return new FileInputStream(f); }
}
