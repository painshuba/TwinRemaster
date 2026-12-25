package dev.twinnative;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.graphics.drawable.BitmapDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.Button;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/** The list of games: add one, play one, and what a long press offers. */
public final class LibraryActivity extends Activity {
    private static final int ADD = 1, IMPORT_SAVE = 2, EXPORT_SAVE = 3, EXPORT_LOG = 4, EXPORT_REMASTER = 5;
    private static final String[] TYPES = {"", "eeprom512", "eeprom8k", "eeprom64k", "eeprom128k", "flash256k", "flash512k", "flash1m", "flash8m", "fram32k"};
    private static final String[] TYPE_NAMES = {"Automatic", "EEPROM 512 bytes", "EEPROM 8 KB", "EEPROM 64 KB", "EEPROM 128 KB", "Flash 256 KB", "Flash 512 KB", "Flash 1 MB", "Flash 8 MB", "FRAM 32 KB"};

    private List<Game> games = new ArrayList<>();
    private Game picked;        // the game a file picker was opened for
    private TextView empty;
    private final BaseAdapter adapter = new BaseAdapter() {
        @Override public int getCount() { return games.size(); }
        @Override public Object getItem(int i) { return games.get(i); }
        @Override public long getItemId(int i) { return i; }
        @Override public View getView(int i, View old, ViewGroup parent) { return row(games.get(i)); }
    };

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        if (b != null && b.getString("picked") != null) picked = new Game(new File(b.getString("picked")));
        int p = dp(20);
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setFitsSystemWindows(true);
        page.setPadding(p, dp(12), p, 0);
        LinearLayout top = new LinearLayout(this);
        top.setGravity(Gravity.CENTER_VERTICAL);
        TextView name = new TextView(this);
        name.setText("TwinRemaster");
        name.setTextSize(24);
        top.addView(name, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        Button add = new Button(this);
        add.setText("Add game");
        add.setOnClickListener(v -> pick(ADD, Intent.ACTION_OPEN_DOCUMENT, null));
        top.addView(add);
        page.addView(top);
        empty = new TextView(this);
        empty.setText("Add a .nds file (or a .zip with one) that you dumped from your own cartridge, or a .twinhd file made here.");
        empty.setTextSize(16);
        empty.setPadding(0, dp(24), 0, 0);
        page.addView(empty);
        ListView list = new ListView(this);
        list.setAdapter(adapter);
        list.setOnItemClickListener((l, v, i, id) -> play(games.get(i)));
        list.setOnItemLongClickListener((l, v, i, id) -> { options(games.get(i)); return true; });
        page.addView(list, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        setContentView(page);
    }

    @Override protected void onResume() { super.onResume(); reload(); afterCrash(); }
    @Override protected void onSaveInstanceState(Bundle b) { super.onSaveInstanceState(b); if (picked != null) b.putString("picked", picked.dir.getPath()); }

    private int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }
    private void say(String s) { Toast.makeText(this, s, Toast.LENGTH_LONG).show(); }

    private void reload() {
        games = Game.all(this);
        empty.setVisibility(games.isEmpty() ? View.VISIBLE : View.GONE);
        adapter.notifyDataSetChanged();
    }

    /** Says so when the last game crashed, once, and offers its log. */
    private void afterCrash() {
        SharedPreferences p = getSharedPreferences("library", MODE_PRIVATE);
        long seen = p.getLong("exitSeen", 0);
        for (ApplicationExitInfo x : getSystemService(ActivityManager.class).getHistoricalProcessExitReasons(getPackageName(), 0, 8)) {
            if (x.getTimestamp() <= seen) break;        // newest first
            if (!String.valueOf(x.getProcessName()).endsWith(":game")) continue;
            int r = x.getReason();
            if (r != ApplicationExitInfo.REASON_CRASH && r != ApplicationExitInfo.REASON_CRASH_NATIVE && r != ApplicationExitInfo.REASON_ANR && r != ApplicationExitInfo.REASON_LOW_MEMORY) continue;
            p.edit().putLong("exitSeen", x.getTimestamp()).apply();
            Game last = null;
            for (Game g : games) if (last == null || g.log().lastModified() > last.log().lastModified()) last = g;
            if (last == null || !last.log().isFile()) return;
            Game g = last;
            String why = r == ApplicationExitInfo.REASON_LOW_MEMORY ? "Android closed it to free memory." : r == ApplicationExitInfo.REASON_ANR ? "It stopped responding." : "It crashed.";
            new AlertDialog.Builder(this).setTitle(g.title + " stopped").setMessage(why + " The log says where. Your save is as the game last wrote it.")
                .setPositiveButton("Export log", (d, w) -> { picked = g; pick(EXPORT_LOG, Intent.ACTION_CREATE_DOCUMENT, fileName(g) + "-log.txt"); }).setNegativeButton("Close", null).show();
            return;
        }
    }

    private View row(Game g) {
        LinearLayout r = new LinearLayout(this);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(0, dp(8), 0, dp(8));
        ImageView icon = new ImageView(this);
        if (g.icon != null) {
            BitmapDrawable d = new BitmapDrawable(getResources(), g.icon);
            d.setFilterBitmap(false);
            icon.setImageDrawable(d);
            icon.setScaleType(ImageView.ScaleType.FIT_CENTER);
        }
        r.addView(icon, new LinearLayout.LayoutParams(dp(56), dp(56)));
        LinearLayout text = new LinearLayout(this);
        text.setOrientation(LinearLayout.VERTICAL);
        text.setPadding(dp(16), 0, 0, 0);
        TextView t = new TextView(this);
        t.setText(g.title);
        t.setTextSize(18);
        text.addView(t);
        TextView s = new TextView(this);
        s.setText(g.code + (g.pack().isFile() ? "" : "  ·  compiles on first start"));
        s.setAlpha(0.7f);
        text.addView(s);
        r.addView(text);
        return r;
    }

    private void play(Game g) { startActivity(new Intent(this, GameActivity.class).putExtra("dir", g.dir.getPath()).putExtra("title", g.title)); }

    private void options(Game g) {
        String[] what = {"Play", "Create remastered file", "Compile again", "Import save", "Export save", "Earlier saves", "Save chip", "Export log", "Remove"};
        new AlertDialog.Builder(this).setTitle(g.title).setItems(what, (d, i) -> {
            picked = g;
            switch (i) {
                case 0: play(g); break;
                case 1: createRemaster(g); break;
                case 2: g.pack().delete(); play(g); break;
                case 3: pick(IMPORT_SAVE, Intent.ACTION_OPEN_DOCUMENT, null); break;
                case 4: if (g.save().isFile()) pick(EXPORT_SAVE, Intent.ACTION_CREATE_DOCUMENT, fileName(g) + ".sav"); else say("This game has no save yet."); break;
                case 5: earlier(g); break;
                case 6: saveType(g); break;
                case 7: if (g.log().isFile()) pick(EXPORT_LOG, Intent.ACTION_CREATE_DOCUMENT, fileName(g) + "-log.txt"); else say("There is no log yet: play the game first."); break;
                case 8: remove(g); break;
            }
        }).show();
    }

    private static String fileName(Game g) { return g.title.replaceAll("[^\\p{L}\\p{N} ._-]", "").trim(); }

    private void earlier(Game g) {
        List<File> all = g.keptSaves();
        if (all.isEmpty()) { say("There are no earlier saves yet. A copy is kept each time you start the game."); return; }
        String[] names = new String[all.size()];
        for (int i = 0; i < names.length; i++) names[i] = all.get(i).getName().replace(".sav", "").replace('.', ':');
        new AlertDialog.Builder(this).setTitle("Go back to a save").setItems(names, (d, i) ->
            new AlertDialog.Builder(this).setTitle("Go back to " + names[i] + "?").setMessage("The current save is kept in this list.").setPositiveButton("Go back", (e, w) -> {
                try (InputStream in = Game.open(all.get(i))) { g.replaceSave(in); say("Done. The game starts from that save."); }
                catch (IOException x) { say("That did not work: " + x.getMessage()); }
            }).setNegativeButton("Cancel", null).show()).show();
    }

    private void saveType(Game g) {
        int now = Math.max(0, java.util.Arrays.asList(TYPES).indexOf(g.readSaveType()));
        new AlertDialog.Builder(this).setTitle("Save chip").setSingleChoiceItems(TYPE_NAMES, now, (d, i) -> {
            try {
                if (i == 0) Files.deleteIfExists(g.saveType().toPath());
                else Files.write(g.saveType().toPath(), TYPES[i].getBytes(StandardCharsets.US_ASCII));
            } catch (IOException e) { say("Could not store the setting: " + e.getMessage()); }
            d.dismiss();
        }).show();
    }

    private void createRemaster(Game g) {
        File[] t = g.textures().listFiles((d, n) -> n.endsWith(".png"));
        int n = t == null ? 0 : t.length;
        String m = n == 0 ? "No textures have been remastered yet. They are made as you play, so play for a while first." : n + " remastered textures so far. Only places you have visited are in it: play on and create it again to add more.";
        new AlertDialog.Builder(this).setTitle("Create remastered file").setMessage("One file with the game, its remastered textures, the picture settings and your save. It opens in TwinRemaster only.\n\n" + m)
            .setPositiveButton("Create", (d, w) -> pick(EXPORT_REMASTER, Intent.ACTION_CREATE_DOCUMENT, fileName(g) + ".twinhd")).setNegativeButton("Cancel", null).show();
    }

    private void remove(Game g) {
        new AlertDialog.Builder(this).setTitle("Remove " + g.title + "?").setMessage("This deletes its save and remastered textures from this device too. Export the save first if you want to keep it.")
            .setPositiveButton("Remove", (d, w) -> { g.delete(); reload(); }).setNegativeButton("Cancel", null).show();
    }

    private void pick(int request, String action, String name) {
        Intent i = new Intent(action).addCategory(Intent.CATEGORY_OPENABLE).setType(name == null ? "*/*" : "application/octet-stream");
        if (name != null) i.putExtra(Intent.EXTRA_TITLE, name);
        if (request == ADD) i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        try { startActivityForResult(i, request); } catch (android.content.ActivityNotFoundException e) { say("This device has no file picker."); }
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null) return;
        List<Uri> uris = new ArrayList<>();
        if (data.getClipData() != null) for (int i = 0; i < data.getClipData().getItemCount(); i++) uris.add(data.getClipData().getItemAt(i).getUri());
        else if (data.getData() != null) uris.add(data.getData());
        Game g = picked;
        if (request == ADD) say(uris.size() > 1 ? "Adding " + uris.size() + " games…" : "Adding the game…");
        new Thread(() -> {
            String msg = null;
            for (Uri u : uris) {
                try {
                    if (request == ADD) {
                        try (InputStream in = getContentResolver().openInputStream(u)) { Game.add(this, in, nameOf(u)); }
                    } else if (g == null) {
                        return;
                    } else if (request == IMPORT_SAVE) {
                        try (InputStream in = getContentResolver().openInputStream(u)) { g.replaceSave(in); }
                        msg = "Save imported.";
                    } else if (request == EXPORT_REMASTER) {
                        runOnUiThread(() -> say("Creating the file…"));
                        try (OutputStream out = getContentResolver().openOutputStream(u, "wt")) { msg = "Done: the game and " + Remaster.pack(g, out) + " textures in one file."; }
                    } else {
                        try (OutputStream out = getContentResolver().openOutputStream(u, "wt")) {
                            for (File f : request == EXPORT_LOG ? new File[]{g.log(), g.lastLog()} : new File[]{g.save()}) {
                                if (!f.isFile()) continue;
                                if (f.equals(g.lastLog())) out.write("\n\n======== the run before ========\n".getBytes(StandardCharsets.UTF_8));
                                try (InputStream in = Game.open(f)) { Game.copy(in, out); }
                            }
                        }
                        msg = "Exported.";
                    }
                } catch (IOException | RuntimeException e) {
                    msg = "That did not work: " + e.getMessage();
                }
            }
            String m = msg;
            runOnUiThread(() -> { if (m != null) say(m); reload(); });
        }).start();
    }

    private String nameOf(Uri u) {
        try (Cursor c = getContentResolver().query(u, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            return c != null && c.moveToFirst() ? c.getString(0) : null;
        }
    }
}
