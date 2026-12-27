package org.halo2recomp.game;

import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.widget.Button;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/* Add maps (the menu's Game page): multiplayer maps from the player's own files, after the game is set up. They pick
 *   - a disc image: the Halo 2 Multiplayer Map Pack's, or Halo 2 for Windows Vista's (Uplift and District);
 *   - a maps ZIP, or a folder: the map files in it are taken out by name and size into <install>/data/maps-import and
 *     sorted by checksum (halo2_mappack --files), whatever the folders are called; a folder can hold a Vista disc's
 *     files too.
 * The importers run here (app_setup.c, libh2setup.so), in a process of its own (AndroidManifest.xml ":maps"): Cancel
 * ends it. What a stopped or failed run added is taken away again, so the game never sees half a map package.
 * The names of the maps added go back to MainActivity ("maps"), which offers the restart. */
public class MapsActivity extends DiscActivity {
    static native int nativeRun(String installDir, int fd, String files, boolean vista);
    static native String nativeProgress();
    static native String nativeFiles();

    private static final int PICK_FILE = 1, PICK_FOLDER = 2;
    private static final int T_TITLE = 0, T_ABOUT = 1, T_FILE = 2, T_FOLDER = 3, T_CANCEL = 4, T_READING = 5, T_ADDING = 6,
            T_VISTA = 7, T_NONE = 8, T_DAMAGED = 9, T_SPACE = 10, T_UNREADABLE = 11, T_NO_PICKER = 12, T_HAVE = 13, T_LEFT = 14;
    static final int TEXTS = 15;
    private static final int NO_SPACE = 6, UNREADABLE = 2;

    /* the maps by file, and the names the game shows */
    static final String PACKAGES = "TDATA/4d530064/$c";
    private static final String[][] MAPS = {
        { "4d53006400000001/containment.map", "Containment" }, { "4d53006400000001/warlock.map", "Warlock" },
        { "4d53006400000002/deltatap.map", "Sanctuary" }, { "4d53006400000002/turf.map", "Turf" },
        { "4d53006400000003/backwash.map", "Backwash" }, { "4d53006400000003/dune.map", "Relic" },
        { "4d53006400000003/elongation.map", "Elongation" }, { "4d53006400000003/gemini.map", "Gemini" },
        { "4d53006400000003/triplicate.map", "Terminal" }, { "4d53006400000004/derelict.map", "Desolation" },
        { "4d53006400000004/highplains2.map", "Tombstone" }, { "4d530064000000a0/needle.map", "Uplift" },
        { "4d530064000000a0/street_sweeper.map", "District" },
    };
    private static final String[] VISTA_FILES = { "needle.map", "street_sweeper.map", "shared.map", "mainmenu.map" };

    private String[] mText;
    private File mPackages, mStage;
    private String mInstall;
    private Button mFile, mFolder;
    private HashSet<String> mBefore;            /* the packages there when a run began */
    private ArrayList<String> mHad;
    private final HashSet<String> mSeen = new HashSet<>();      /* file names met, to say which maps were not taken */
    private volatile boolean mRunning, mStop, mReading;
    private volatile int mRead;                 /* permille of the ZIP or folder read */

    static ArrayList<String> installed(String install) {
        ArrayList<String> a = new ArrayList<>();
        for (String[] m : MAPS) if (new File(install, "data/" + PACKAGES + "/" + m[0]).isFile()) a.add(m[1]);
        return a;
    }
    static int count() { return MAPS.length; }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        mText = getIntent().getStringArrayExtra("text");
        mInstall = getIntent().getStringExtra("install");
        if (mText == null || mText.length < TEXTS || mInstall == null || mInstall.isEmpty()) { finish(); return; }
        System.loadLibrary("h2setup");
        mPackages = new File(mInstall, "data/" + PACKAGES);
        mStage = new File(mInstall, "data/maps-import");
        mFile = button(mText[T_FILE], () -> pick(PICK_FILE));
        mFolder = button(mText[T_FOLDER], () -> pick(PICK_FOLDER));
        build(mText[T_TITLE], mText[T_ABOUT], mFile, mFolder, button(mText[T_CANCEL], this::cancel));
        mFile.requestFocus();
    }

    private void pick(int what) {
        if (mRunning) return;
        Intent i = new Intent(what == PICK_FILE ? Intent.ACTION_OPEN_DOCUMENT : Intent.ACTION_OPEN_DOCUMENT_TREE);
        if (what == PICK_FILE) {
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");                   /* .iso has no reliable MIME type */
        }
        try { startActivityForResult(i, what); }
        catch (Exception e) { mError.setText(mText[T_NO_PICKER]); }
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (res != RESULT_OK || data == null || data.getData() == null || mRunning) return;
        run(data.getData(), req == PICK_FOLDER);
    }

    private void enable(boolean on) {
        for (Button b : new Button[] { mFile, mFolder }) { b.setEnabled(on); b.setAlpha(on ? 1f : 0.4f); }
    }

    private void run(final Uri what, final boolean folder) {
        mRunning = true;
        mStop = false;
        mReading = true;
        mRead = 0;
        mError.setText("");
        enable(false);
        mBar.setProgress(0);
        mBar.setVisibility(android.view.View.VISIBLE);
        mStatus.setText(mText[T_READING]);
        mHad = installed(mInstall);
        mSeen.clear();
        mBefore = new HashSet<>();
        String[] now = mPackages.list();
        if (now != null) for (String n : now) mBefore.add(n);
        new Thread(() -> {
            int r;
            try {
                clear(mStage);
                r = folder ? folder(what) : file(what);
            } catch (IOException e) {
                r = mInstallFull() ? NO_SPACE : UNREADABLE;
            } catch (Exception e) {
                r = UNREADABLE;
            }
            clear(mStage);
            final int code = r;
            runOnUiThread(() -> finished(code));
        }, "h2maps").start();
        mBar.postDelayed(new Runnable() {
            @Override public void run() {
                if (!mRunning) return;
                int m = mRead;
                String t = mText[T_READING];
                if (!mReading) {
                    String[] p = nativeProgress().split("\n", -1);
                    try { m = Integer.parseInt(p[0]); } catch (Exception e) { }
                    t = mText[p.length > 1 && p[1].equals("vista") ? T_VISTA : T_ADDING];
                }
                mBar.setProgress(m);
                mStatus.setText(t + "  " + m / 10 + "%");
                mBar.postDelayed(this, 250);
            }
        }, 250);
    }

    private boolean mInstallFull() { return new File(mInstall).getUsableSpace() < (100L << 20); }

    private int natively(int fd, boolean vista) {
        mReading = false;
        return nativeRun(mInstall, fd, mStage.getAbsolutePath(), vista);
    }

    /* the map files' sizes by name (lower case): several share a name */
    private static HashMap<String, HashSet<Long>> wanted() {
        HashMap<String, HashSet<Long>> w = new HashMap<>();
        for (String line : nativeFiles().split("\n")) {
            String[] c = line.split("\t");
            if (c.length != 2) continue;
            String n = c[0].toLowerCase(java.util.Locale.ROOT);
            if (!w.containsKey(n)) w.put(n, new HashSet<>());
            w.get(n).add(Long.parseLong(c[1]));
        }
        return w;
    }

    private void copy(InputStream in, File to, long most) throws IOException {
        byte[] buf = new byte[1 << 18];
        long n = 0;
        int r;
        try (OutputStream out = new FileOutputStream(to)) {
            while ((r = in.read(buf)) > 0) {
                if (mStop) throw new IOException("stopped");
                if ((n += r) > most) return;    /* not the file its name says: the checksum refuses it */
                out.write(buf, 0, r);
            }
        }
    }

    private int file(Uri u) throws IOException {
        try (ParcelFileDescriptor f = getContentResolver().openFileDescriptor(u, "r")) {
            FileInputStream in = new FileInputStream(f.getFileDescriptor());
            byte[] head = new byte[4];
            if (in.read(head) != 4) return UNREADABLE;
            in.getChannel().position(0);
            if (head[0] != 'P' || head[1] != 'K') return natively(f.getFd(), false);
            /* a ZIP: only the files that can be maps are written */
            HashMap<String, HashSet<Long>> want = wanted();
            final long size = Math.max(1, f.getStatSize());
            mStage.mkdirs();
            int n = 0;
            InputStream counted = new java.io.BufferedInputStream(new java.io.FilterInputStream(in) {
                long done;
                @Override public int read(byte[] b, int o, int l) throws IOException {
                    if (mStop) throw new IOException("stopped");
                    int r = super.read(b, o, l);
                    if (r > 0) { done += r; mRead = (int) (done * 1000 / size); }
                    return r;
                }
            }, 1 << 18);
            ZipInputStream z = new ZipInputStream(counted);
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                String name = e.getName().replace('\\', '/');
                name = name.substring(name.lastIndexOf('/') + 1).toLowerCase(java.util.Locale.ROOT);
                HashSet<Long> sizes = want.get(name);
                mSeen.add(name);
                if (e.isDirectory() || sizes == null || n >= 500) continue;
                if (e.getSize() >= 0 && !sizes.contains(e.getSize())) continue;
                copy(z, new File(mStage, n++ + "_" + name), java.util.Collections.max(sizes));
            }
        }
        return natively(-1, false);
    }

    private static class Doc { Uri uri; String name; long size; }

    /* every file under a folder, with the Vista disc's four map files apart when they lie together */
    private void walk(Uri tree, String id, int depth, HashMap<String, HashSet<Long>> want, ArrayList<Doc> maps,
            ArrayList<Doc> vista, int[] seen) {
        ArrayList<String> dirs = new ArrayList<>();
        HashMap<String, Doc> here = new HashMap<>();
        Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
        try (Cursor c = getContentResolver().query(kids, new String[] { DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE }, null, null, null)) {
            while (c != null && c.moveToNext() && seen[0]++ < 20000 && !mStop) {
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) { dirs.add(c.getString(0)); continue; }
                Doc d = new Doc();
                d.uri = DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0));
                d.name = String.valueOf(c.getString(1)).toLowerCase(java.util.Locale.ROOT);
                d.size = c.getLong(3);
                HashSet<Long> sizes = want.get(d.name);
                mSeen.add(d.name);
                if (sizes != null && sizes.contains(d.size)) { if (maps.size() < 500) maps.add(d); }
                else here.put(d.name, d);
            }
        } catch (RuntimeException e) { return; }        /* a folder that cannot be listed */
        if (vista.isEmpty()) {
            for (String v : VISTA_FILES) if (here.containsKey(v)) vista.add(here.get(v));
            if (vista.size() < VISTA_FILES.length) vista.clear();
        }
        if (depth < 10) for (String d : dirs) walk(tree, d, depth + 1, want, maps, vista, seen);
    }

    private void fetch(ArrayList<Doc> docs, boolean numbered) throws IOException {
        long total = 1, done = 0;
        int n = 0;
        clear(mStage);
        mStage.mkdirs();
        mRead = 0;
        mReading = true;
        for (Doc d : docs) total += d.size;
        for (Doc d : docs) {
            try (InputStream in = getContentResolver().openInputStream(d.uri)) {
                if (in == null) throw new IOException("unreadable");
                copy(in, new File(mStage, (numbered ? n++ + "_" : "") + d.name), d.size);
            }
            done += d.size;
            mRead = (int) (done * 1000 / total);
        }
    }

    private int folder(Uri tree) throws IOException {
        ArrayList<Doc> maps = new ArrayList<>(), vista = new ArrayList<>();
        walk(tree, DocumentsContract.getTreeDocumentId(tree), 0, wanted(), maps, vista, new int[1]);
        int r = 4;
        if (!maps.isEmpty()) {
            fetch(maps, true);
            r = natively(-1, false);
        }
        if (vista.isEmpty() || mStop || r == NO_SPACE) return r;
        fetch(vista, false);
        int v = natively(-1, true);
        return v == 0 || r != 0 ? v : r;
    }

    private void finished(int code) {
        if (mStop) return;
        mRunning = false;
        if (code != 0) undo();
        ArrayList<String> now = installed(mInstall);
        String left = left(now);
        now.removeAll(mHad);
        if (code == 0 && !now.isEmpty()) {
            setResult(RESULT_OK, new Intent().putExtra("maps", String.join(", ", now)).putExtra("left", left));
            finish();
            return;
        }
        mBar.setVisibility(android.view.View.GONE);
        mStatus.setText(code == 0 ? mText[T_HAVE] : "");
        enable(true);
        mError.setText(left);
        if (code != 0) mError.setText(mText[code == 3 || code == 4 ? T_NONE : code == 5 ? T_DAMAGED : code == 6 ? T_SPACE : T_UNREADABLE]
                + (left.isEmpty() ? "" : "\n" + left));
        mFile.requestFocus();
    }

    /* the maps whose file was there and is no use: damaged, or Uplift and District as version 1.2.4 built them */
    private String left(ArrayList<String> have) {
        ArrayList<String> a = new ArrayList<>();
        for (String[] m : MAPS)
            if (mSeen.contains(m[0].substring(m[0].indexOf('/') + 1)) && !have.contains(m[1])) a.add(m[1]);
        return a.isEmpty() ? "" : mText[T_LEFT] + " " + String.join(", ", a);
    }

    /* the packages this run began, and half-written files in the others */
    private void undo() {
        File[] dirs = mPackages.listFiles();
        for (int i = 0; dirs != null && i < dirs.length; i++) {
            if (!mBefore.contains(dirs[i].getName())) { clear(dirs[i]); continue; }
            File[] f = dirs[i].listFiles();
            for (int k = 0; f != null && k < f.length; k++) if (f[k].getName().endsWith(".part")) f[k].delete();
        }
    }
    /* a folder of files (none of these holds folders) */
    private static void clear(File dir) {
        File[] f = dir.listFiles();
        for (int i = 0; f != null && i < f.length; i++) f[i].delete();
        dir.delete();
    }

    private void cancel() {
        final boolean running = mRunning;
        mStop = true;
        setResult(RESULT_CANCELED);
        finish();
        if (!running) return;
        mBar.postDelayed(() -> {
            undo();
            clear(mStage);
            android.os.Process.killProcess(android.os.Process.myPid());
        }, 300);
    }

    @Override
    public void onBackPressed() { if (!mRunning) super.onBackPressed(); }     /* Cancel stops a copy */
}
