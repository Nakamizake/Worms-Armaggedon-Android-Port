package org.waport.android;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

import org.libsdl.app.SDLActivity;

/**
 * The app's first screen. The public APK carries no game: on the first start the player
 * picks their own Worms Armageddon folder (or a .zip of it), copied from their PC, and it is
 * copied into the app's internal files/game, where the game (src/port/main.c) looks first.
 * Once a game is there (or the APK bundles one: a private test build), this screen only
 * starts SDLActivity.
 *
 * WA.exe must be the Steam release of 3.8.1: the port runs code translated from that very
 * file, so any other WA.exe (another release, a patched one) is refused by its SHA-256.
 */
public class SetupActivity extends Activity {
    /** SHA-256 of WA.exe 3.8.1, Steam release (3 600 384 bytes). */
    static final String WA_EXE_SHA256 = "d6c449c75916a0941d1163afc2a91f1e72a31600609bb9b766f2302ca80164eb";
    static final int PICK_FOLDER = 1, PICK_ZIP = 2;
    /** How deep under the picked folder (or inside the .zip) WA.exe may sit. */
    static final int MAX_DEPTH = 3;

    boolean pt;
    TextView status;
    ProgressBar bar;
    Button folderButton, zipButton;
    ScrollView scroll;
    volatile boolean busy;

    /** The status line, scrolled into view (on small screens it sits below the fold). */
    void say(String s) {
        status.setText(s);
        scroll.post(new Runnable() {
            @Override public void run() { scroll.fullScroll(View.FOCUS_DOWN); }
        });
    }

    /** A message for the player (no stack trace). */
    static class SetupError extends Exception {
        SetupError(String m) { super(m); }
    }

    String t(String en, String ptBr) { return pt ? ptBr : en; }

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (gameReady()) {
            startGame();
            return;
        }
        pt = "pt".equals(Locale.getDefault().getLanguage());
        buildUi();
    }

    boolean gameReady() {
        if (new File(getFilesDir(), "game/WA.exe").isFile()) return true;
        File ext = getExternalFilesDir(null);
        if (ext != null && new File(ext, "game/WA.exe").isFile()) return true;
        try {
            getAssets().open("game.id").close();         /* a private build with the game inside */
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    void startGame() {
        startActivity(new Intent(this, SDLActivity.class));
        overridePendingTransition(0, 0);
        finish();
    }

    int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    TextView text(String s, float sp, int color) {
        TextView v = new TextView(this);
        v.setText(s);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        v.setTextColor(color);
        v.setLineSpacing(0, 1.15f);
        return v;
    }

    Button button(String s, final int what) {
        Button b = new Button(this);
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
        b.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { pick(what); }
        });
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(dp(300), LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = lp.rightMargin = dp(8);
        b.setLayoutParams(lp);
        return b;
    }

    void buildUi() {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        col.setPadding(dp(32), dp(20), dp(32), dp(20));

        TextView title = text("W:A Port", 26, 0xFFFFFFFF);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        col.addView(title);

        TextView body = text(t(
            "This app does not include the game. You need your own copy of Worms Armageddon 3.8.1 "
            + "from Steam.\n\n"
            + "1. On your PC, open the game folder (Steam: Worms Armageddon > Manage > Browse local "
            + "files) and copy it to this phone, as a folder or as a .zip file.\n"
            + "2. Tap a button below and pick that folder (the one with WA.exe) or the .zip.\n\n"
            + "The game is copied into the app (about 600 MB of free space needed). You can delete "
            + "your copy afterwards.",
            "Este app não inclui o jogo. Você precisa da sua própria cópia do Worms Armageddon 3.8.1 "
            + "da Steam.\n\n"
            + "1. No PC, abra a pasta do jogo (Steam: Worms Armageddon > Gerenciar > Procurar arquivos "
            + "locais) e copie ela para este celular, como pasta ou como arquivo .zip.\n"
            + "2. Toque num botão abaixo e escolha essa pasta (a que tem o WA.exe) ou o .zip.\n\n"
            + "O jogo é copiado para dentro do app (precisa de uns 600 MB livres). Depois você pode "
            + "apagar a sua cópia."), 16, 0xFFCCCCD6);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        blp.topMargin = dp(12);
        body.setLayoutParams(blp);
        body.setMaxWidth(dp(640));
        col.addView(body);

        folderButton = button(t("Choose the game folder", "Escolher a pasta do jogo"), PICK_FOLDER);
        zipButton = button(t("Choose a .zip of the game", "Escolher um .zip do jogo"), PICK_ZIP);
        LinearLayout row = new LinearLayout(this);              /* side by side: landscape */
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_HORIZONTAL);
        row.setPadding(0, dp(14), 0, 0);
        row.addView(folderButton);
        row.addView(zipButton);
        col.addView(row);

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(dp(320), LinearLayout.LayoutParams.WRAP_CONTENT);
        plp.topMargin = dp(16);
        bar.setLayoutParams(plp);
        bar.setVisibility(View.GONE);
        col.addView(bar);

        status = text("", 15, 0xFFFFD25A);
        status.setGravity(Gravity.CENTER_HORIZONTAL);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        slp.topMargin = dp(10);
        status.setLayoutParams(slp);
        col.addView(status);

        scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(0xFF1C1C24);
        scroll.addView(col);
        setContentView(scroll);
    }

    void pick(int what) {
        if (busy) return;
        Intent i;
        if (what == PICK_FOLDER) {
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        } else {
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {
                "application/zip", "application/x-zip-compressed", "application/octet-stream" });
        }
        try {
            startActivityForResult(i, what);
        } catch (ActivityNotFoundException e) {
            say(t("This phone has no file picker.", "Este celular não tem seletor de arquivos."));
        }
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        final int what = request;
        final Uri uri = data.getData();
        setBusy(true);
        say(t("Looking for WA.exe...", "Procurando o WA.exe..."));
        new Thread(new Runnable() {
            @Override public void run() { importGame(what, uri); }
        }, "wa_setup").start();
    }

    @Override
    public void onBackPressed() {
        if (!busy) super.onBackPressed();
    }

    void setBusy(boolean b) {
        busy = b;
        folderButton.setEnabled(!b);
        zipButton.setEnabled(!b);
        bar.setVisibility(b ? View.VISIBLE : View.GONE);
        bar.setProgress(0);
    }

    long lastShown;

    void progress(final long done, final long total) {
        long now = System.currentTimeMillis();
        if (now - lastShown < 200 && done < total) return;
        lastShown = now;
        runOnUiThread(new Runnable() {
            @Override public void run() {
                bar.setProgress(total > 0 ? (int) (done * 1000 / total) : 0);
                say(t("Copying the game... ", "Copiando o jogo... ")
                    + (done >> 20) + " / " + (total >> 20) + " MB");
            }
        });
    }

    void importGame(int what, Uri uri) {
        File tmp = new File(getFilesDir(), "game.import");
        String error;
        try {
            deleteTree(tmp);
            if (!tmp.mkdirs()) throw new IOException("cannot create " + tmp);
            File root = what == PICK_FOLDER ? copyFolder(uri, tmp) : unzip(uri, tmp);
            File game = new File(getFilesDir(), "game");
            deleteTree(game);
            if (!root.renameTo(game)) throw new IOException("cannot rename " + root + " to " + game);
            deleteTree(tmp);
            runOnUiThread(new Runnable() {
                @Override public void run() { startGame(); }
            });
            return;
        } catch (SetupError e) {
            error = e.getMessage();
        } catch (Exception e) {
            error = t("The copy failed: ", "A cópia falhou: ") + e.getMessage();
        }
        deleteTree(tmp);
        final String msg = error;
        runOnUiThread(new Runnable() {
            @Override public void run() {
                setBusy(false);
                say(msg);
            }
        });
    }

    String noExe() {
        return t("No WA.exe found there. Pick the Worms Armageddon folder itself (the one with WA.exe in it).",
                 "Não achei o WA.exe aí. Escolha a própria pasta do Worms Armageddon (a que tem o WA.exe dentro).");
    }

    String wrongExe() {
        return t("This WA.exe is not the Steam release of Worms Armageddon 3.8.1, the only one this port runs. "
                 + "Update the game on Steam and copy its folder again (without WormKit or other patches to WA.exe).",
                 "Este WA.exe não é o do Worms Armageddon 3.8.1 da Steam, o único que este port roda. "
                 + "Atualize o jogo na Steam e copie a pasta de novo (sem WormKit ou outros patches no WA.exe).");
    }

    void checkSpace(long need) throws SetupError {
        long free = getFilesDir().getUsableSpace();
        if (free < need + (64L << 20))
            throw new SetupError(t("Not enough free space: ", "Espaço livre insuficiente: ")
                + (need >> 20) + t(" MB needed, ", " MB necessários, ") + (free >> 20) + t(" MB free.", " MB livres."));
    }

    // ---- a folder picked with ACTION_OPEN_DOCUMENT_TREE -----------------------------------

    static class Doc {
        String id, name;
        boolean dir;
        long size;
    }

    List<Doc> children(Uri tree, String parentId) {
        List<Doc> out = new ArrayList<>();
        Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parentId);
        String[] cols = { DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                          DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE };
        try (Cursor c = getContentResolver().query(kids, cols, null, null, null)) {
            while (c != null && c.moveToNext()) {
                Doc d = new Doc();
                d.id = c.getString(0);
                d.name = c.getString(1);
                d.dir = DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2));
                d.size = c.isNull(3) ? 0 : c.getLong(3);
                out.add(d);
            }
        }
        return out;
    }

    /** The shallowest folder under parentId holding WA.exe, breadth first; its document id. */
    String findGameFolder(Uri tree, String rootId) {
        List<String> level = new ArrayList<>();
        level.add(rootId);
        for (int depth = 0; depth <= MAX_DEPTH && !level.isEmpty(); depth++) {
            List<String> next = new ArrayList<>();
            for (String id : level) {
                for (Doc d : children(tree, id)) {
                    if (!d.dir && "WA.exe".equalsIgnoreCase(d.name)) return id;
                    if (d.dir) next.add(d.id);
                }
            }
            level = next;
        }
        return null;
    }

    void listFiles(Uri tree, String id, String rel, List<Doc> files, List<String> paths) {
        for (Doc d : children(tree, id)) {
            String p = rel.isEmpty() ? d.name : rel + "/" + d.name;
            if (d.dir) {
                listFiles(tree, d.id, p, files, paths);
            } else {
                files.add(d);
                paths.add(p);
            }
        }
    }

    File copyFolder(Uri tree, File tmp) throws Exception {
        String gameId = findGameFolder(tree, DocumentsContract.getTreeDocumentId(tree));
        if (gameId == null) throw new SetupError(noExe());
        List<Doc> files = new ArrayList<>();
        List<String> paths = new ArrayList<>();
        listFiles(tree, gameId, "", files, paths);
        long total = 0;
        Doc exe = null;
        for (int i = 0; i < files.size(); i++) {
            total += files.get(i).size;
            if ("WA.exe".equalsIgnoreCase(paths.get(i))) exe = files.get(i);
        }
        if (exe == null) throw new SetupError(noExe());
        try (InputStream in = open(tree, exe)) {
            if (!WA_EXE_SHA256.equals(sha256(in))) throw new SetupError(wrongExe());
        }
        checkSpace(total);
        File root = new File(tmp, "game");
        long done = 0;
        byte[] buf = new byte[1 << 16];
        for (int i = 0; i < files.size(); i++) {
            File out = new File(root, paths.get(i));
            File parent = out.getParentFile();
            if (parent != null) parent.mkdirs();
            try (InputStream in = open(tree, files.get(i)); OutputStream os = new FileOutputStream(out)) {
                for (int n; (n = in.read(buf)) > 0;) {
                    os.write(buf, 0, n);
                    done += n;
                    progress(done, total);
                }
            }
        }
        return root;
    }

    InputStream open(Uri tree, Doc d) throws IOException {
        InputStream in = getContentResolver().openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, d.id));
        if (in == null) throw new IOException("cannot open " + d.name);
        return in;
    }

    // ---- a .zip picked with ACTION_OPEN_DOCUMENT ------------------------------------------

    static class Counting extends FilterInputStream {
        long count;
        Counting(InputStream in) { super(in); }
        @Override public int read() throws IOException {
            int b = super.read();
            if (b >= 0) count++;
            return b;
        }
        @Override public int read(byte[] b, int off, int len) throws IOException {
            int n = super.read(b, off, len);
            if (n > 0) count += n;
            return n;
        }
    }

    long uriSize(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, new String[] { OpenableColumns.SIZE }, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getLong(0);
        } catch (Exception ignored) {
        }
        return 0;
    }

    File unzip(Uri uri, File tmp) throws Exception {
        long total = uriSize(uri);
        if (total > 0) checkSpace(total);
        InputStream raw = getContentResolver().openInputStream(uri);
        if (raw == null) throw new IOException("cannot open the .zip");
        File best = null;
        int bestDepth = Integer.MAX_VALUE;
        String canon = tmp.getCanonicalPath() + File.separator;
        byte[] buf = new byte[1 << 16];
        try (Counting count = new Counting(raw); ZipInputStream zip = new ZipInputStream(count)) {
            for (ZipEntry e; (e = zip.getNextEntry()) != null;) {
                String name = e.getName().replace('\\', '/');
                File out = new File(tmp, name);
                if (!out.getCanonicalPath().startsWith(canon)) continue;      /* nothing outside tmp */
                if (e.isDirectory()) {
                    out.mkdirs();
                    continue;
                }
                File parent = out.getParentFile();
                if (parent != null) parent.mkdirs();
                try (OutputStream os = new FileOutputStream(out)) {
                    for (int n; (n = zip.read(buf)) > 0;) {
                        os.write(buf, 0, n);
                        progress(count.count, total);
                    }
                }
                int depth = name.split("/").length - 1;
                if ("WA.exe".equalsIgnoreCase(out.getName()) && depth <= MAX_DEPTH && depth < bestDepth) {
                    best = parent;
                    bestDepth = depth;
                }
            }
        } catch (java.util.zip.ZipException e) {
            throw new SetupError(t("That file is not a valid .zip: ", "Esse arquivo não é um .zip válido: ") + e.getMessage());
        }
        if (best == null) throw new SetupError(noExe());
        File exe = null;
        for (File f : best.listFiles()) if ("WA.exe".equalsIgnoreCase(f.getName())) exe = f;
        try (InputStream in = new FileInputStream(exe)) {
            if (!WA_EXE_SHA256.equals(sha256(in))) throw new SetupError(wrongExe());
        }
        if (!exe.getName().equals("WA.exe") && !exe.renameTo(new File(best, "WA.exe")))
            throw new IOException("cannot rename " + exe);
        return best;
    }

    // ---- helpers ---------------------------------------------------------------------------

    static String sha256(InputStream in) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        byte[] buf = new byte[1 << 16];
        for (int n; (n = in.read(buf)) > 0;) md.update(buf, 0, n);
        StringBuilder sb = new StringBuilder();
        for (byte b : md.digest()) sb.append(String.format(Locale.ROOT, "%02x", b & 0xFF));
        return sb.toString();
    }

    static void deleteTree(File f) {
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteTree(k);
        f.delete();
    }
}
