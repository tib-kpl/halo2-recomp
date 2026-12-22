package org.halo2recomp.game;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/* A custom Vulkan driver (Turnip and the like, for Adreno GPUs) imported from the settings menu. The native side
 * (vk_dyn.c, with libadrenotools) reads <files>/vkdrivers/active.txt at the next start:
 *   line 1  the driver's folder under vkdrivers/ (inside the app's own storage: a driver cannot be loaded from a card)
 *   line 2  the library's file name
 *   line 3  a name to show
 * "starting" is made by the native side when it opens a custom driver and removed here once frames are shown; if it is
 * still there at the next start the driver never drew and is switched off (active.failed). */
final class VulkanDriver {
    private VulkanDriver() { }

    private static File root(Context c) { return new File(c.getFilesDir(), "vkdrivers"); }

    /* the name of the driver in use, "" for the system one */
    static String active(Context c) {
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(new File(root(c), "active.txt")))) {
            r.readLine();
            r.readLine();
            String n = r.readLine();
            return n == null ? "" : n.trim();
        } catch (Exception e) {
            return "";
        }
    }

    static boolean failed(Context c) { return new File(root(c), "active.failed").exists(); }

    /* back to the system driver (the imported files stay) */
    static void useSystem(Context c) {
        new File(root(c), "active.txt").delete();
        new File(root(c), "active.failed").delete();
        new File(root(c), "starting").delete();
    }

    /* frames are shown: the driver works */
    static void started(Context c) { new File(root(c), "starting").delete(); }

    private static String displayName(Context c, Uri uri) {
        try (Cursor q = c.getContentResolver().query(uri, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (q != null && q.moveToFirst()) return q.getString(0);
        } catch (Exception e) { }
        String p = uri.getLastPathSegment();
        return p == null ? "driver.so" : p.substring(p.lastIndexOf('/') + 1);
    }

    private static String safe(String s) { return s.replaceAll("[^A-Za-z0-9._-]", "_"); }

    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] b = new byte[1 << 16];
        for (int n; (n = in.read(b)) > 0; ) out.write(b, 0, n);
    }

    /* imports a driver from a .zip (the AdrenoTools packages: meta.json and the library) or a bare .so; makes it the
     * active one and returns its name */
    static String importFrom(Context c, Uri uri) throws IOException {
        String file = displayName(c, uri);
        File dir = new File(root(c), safe(file.replaceAll("\\.[A-Za-z0-9]+$", "")) + "_" + Integer.toHexString(uri.toString().hashCode()));
        deleteTree(dir);
        if (!dir.mkdirs()) throw new IOException("cannot create " + dir);
        String lib = null, name = null, metaLib = null;
        try (InputStream raw = c.getContentResolver().openInputStream(uri)) {
            java.io.BufferedInputStream in = new java.io.BufferedInputStream(raw, 1 << 16);
            in.mark(8);
            byte[] magic = new byte[4];
            int got = in.read(magic);
            in.reset();
            if (got == 4 && magic[0] == 'P' && magic[1] == 'K') {
                try (ZipInputStream z = new ZipInputStream(in)) {
                    for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                        String n = e.getName();
                        String base = n.substring(n.lastIndexOf('/') + 1);
                        if (e.isDirectory() || base.isEmpty()) continue;
                        if (base.equals("meta.json")) {
                            ByteArrayOutputStream m = new ByteArrayOutputStream();
                            copy(z, m);
                            try {
                                org.json.JSONObject j = new org.json.JSONObject(m.toString("UTF-8"));
                                metaLib = j.optString("libraryName", null);
                                name = j.optString("name", null);
                            } catch (org.json.JSONException x) { }
                        } else if (base.endsWith(".so")) {
                            try (FileOutputStream o = new FileOutputStream(new File(dir, base))) { copy(z, o); }
                            if (lib == null || base.startsWith("vulkan")) lib = base;
                        }
                    }
                }
                if (metaLib != null && new File(dir, metaLib).exists()) lib = metaLib;
            } else if (got == 4 && magic[0] == 0x7F && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') {
                lib = safe(file.endsWith(".so") ? file : file + ".so");
                try (FileOutputStream o = new FileOutputStream(new File(dir, lib))) { copy(in, o); }
            } else {
                throw new IOException("not a driver: choose a .zip made for AdrenoTools or a .so");
            }
        }
        if (lib == null) throw new IOException("no library (.so) in this file");
        if (name == null || name.isEmpty()) name = file;
        File root = root(c);
        try (FileOutputStream o = new FileOutputStream(new File(root, "active.txt"))) {
            o.write((dir.getName() + "\n" + lib + "\n" + name.replace('\n', ' ') + "\n").getBytes("UTF-8"));
        }
        new File(root, "active.failed").delete();
        new File(root, "starting").delete();
        return name;
    }

    private static void deleteTree(File f) {
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteTree(k);
        f.delete();
    }
}
