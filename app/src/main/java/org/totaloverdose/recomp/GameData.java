package org.totaloverdose.recomp;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/** The user's own copy of the PC game, in the app's external files folder. */
final class GameData {
    /** The lifted code only matches this TOD.exe. */
    private static final String EXE_SHA256 =
        "84c2d453acd1c0a0c70e30401e7ddf5add02e39b3b1455ef2456338bdfc6ec30";

    /** Newest expansion file version this app knows, see versionCode in build.gradle. */
    private static final int BUILD = 2;

    interface Progress { void update(long done, long total, String file); }
    private record Item(Uri uri, String path, long size) {}

    private GameData() {}

    static File dir(Context context) { return new File(context.getExternalFilesDir(null), "game"); }
    static File exe(Context context) { return new File(dir(context), "TOD.exe"); }

    /**
     * The expansion file made by tools/make_package.py, or null. The game reads
     * its large archives straight from it (win32_archive.c), so they are never
     * unpacked and take their space once.
     */
    static File expansion(Context context) {
        File[] files = context.getObbDir() == null ? null : context.getObbDir().listFiles();
        String end = "." + context.getPackageName() + ".obb";
        // A folder made by adb cannot be listed, but its files can still be opened.
        File best = null;
        for (int code = BUILD; code > 0 && best == null; --code) {
            File named = new File(context.getObbDir(), "main." + code + end);
            if (context.getObbDir() != null && named.canRead()) best = named;
        }
        if (files != null)
            for (File file : files)
                if (file.getName().startsWith("main.") && file.getName().endsWith(end) && file.canRead()
                        && (best == null || version(file) > version(best))) best = file;
        return best != null ? best : bundled(context);
    }

    private static final String INSIDE = "assets/game/";

    /** The installed APK itself, if tools/make_package.py --bundle put the game in it. */
    private static File bundled(Context context) {
        try {
            context.getAssets().openFd("game/blocks.naz").close();
            return new File(context.getPackageCodePath());
        } catch (IOException e) {
            return null;
        }
    }

    private static int version(File obb) {
        try {
            return Integer.parseInt(obb.getName().split("\\.")[1]);
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    /** The programs are loaded by path, so they (9 MB) are copied out once. */
    private static void unpackPrograms(File obb, File dir) throws IOException {
        try (ZipFile zip = new ZipFile(obb)) {
            for (String name : new String[] {"TOD.exe", "DieselPowerImplementation.dll", "binkw32.dll", "dpconfig.dpc"}) {
                ZipEntry entry = zip.getEntry(obb.getName().endsWith(".apk") ? INSIDE + name : name);
                if (entry == null) throw new IOException(name + " is missing");
                File target = new File(dir, name), part = new File(dir, name + ".part");
                if (target.length() == entry.getSize()) continue;
                try (InputStream in = zip.getInputStream(entry); OutputStream out = new FileOutputStream(part)) {
                    byte[] buffer = new byte[1 << 16];
                    for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
                }
                if (!part.renameTo(target)) throw new IOException("cannot write " + name);
            }
        }
    }

    /** Null if ready, otherwise what is wrong. */
    static String problem(Context context) {
        // Create the folder ourselves: one made by adb belongs to the shell and is unreadable here.
        File dir = dir(context), exe = exe(context);
        if (!dir.isDirectory()) dir.mkdirs();
        if (dir.list() == null) return "Android blocks access to " + dir + ".\nDelete that folder, open the app once, then copy again.";
        File obb = expansion(context);
        if (obb != null) {
            try {
                unpackPrograms(obb, dir);
            } catch (IOException e) {
                return "The expansion file " + obb.getName() + " is not usable: " + e.getMessage();
            }
        } else if (new File(dir, ".incomplete").exists()) {
            return "The last copy did not finish.";
        } else if (exe.isFile() && !new File(dir, "blocks.naz").isFile()) {
            return "The expansion file is missing.";
        }
        if (!exe.isFile()) return "Game files are not installed yet.";
        try {
            String hash = sha256(exe);
            if (!hash.equals(EXE_SHA256)) return "This TOD.exe is a different version (" + hash.substring(0, 8) + ").";
        } catch (IOException e) {
            return "Could not read TOD.exe: " + e.getMessage();
        }
        return null;
    }

    private static String sha256(File file) throws IOException {
        try (InputStream in = new FileInputStream(file)) {
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            byte[] buffer = new byte[1 << 16];
            for (int n; (n = in.read(buffer)) > 0; ) digest.update(buffer, 0, n);
            StringBuilder text = new StringBuilder();
            for (byte b : digest.digest()) text.append(String.format(Locale.ROOT, "%02x", b));
            return text.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }

    /** Copies the picked folder. It must contain TOD.exe directly. */
    static void copyFrom(Context context, Uri tree, Progress progress) throws IOException {
        ContentResolver resolver = context.getContentResolver();
        List<Item> items = new ArrayList<>();
        list(resolver, tree, DocumentsContract.getTreeDocumentId(tree), "", items);
        long total = 0;
        boolean found = false;
        for (Item item : items) {
            total += Math.max(0, item.size);
            found |= item.path.equalsIgnoreCase("TOD.exe");
        }
        if (!found) throw new IOException("TOD.exe is not in that folder.");
        File root = dir(context);
        if (!root.isDirectory() && !root.mkdirs()) throw new IOException("Cannot create " + root);
        if (root.getUsableSpace() < total) throw new IOException("Not enough free space (" + (total >> 20) + " MB needed).");
        File marker = new File(root, ".incomplete");
        new FileOutputStream(marker).close();
        String prefix = root.getCanonicalPath() + File.separator;
        long done = 0;
        byte[] buffer = new byte[1 << 18];
        for (Item item : items) {
            File target = item.path.equalsIgnoreCase("TOD.exe") ? exe(context) : new File(root, item.path);
            if (!target.getCanonicalPath().startsWith(prefix)) throw new IOException("Bad file name " + item.path);
            File parent = target.getParentFile();
            if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("Cannot create " + parent);
            progress.update(done, total, item.path);
            if (target.isFile() && target.length() == item.size && !target.equals(exe(context))) {
                done += item.size;  // Already copied by an interrupted run.
                continue;
            }
            File part = new File(target.getPath() + ".part");
            try (InputStream in = resolver.openInputStream(item.uri); OutputStream out = new FileOutputStream(part)) {
                if (in == null) throw new IOException("Cannot open " + item.path);
                for (int n; (n = in.read(buffer)) > 0; ) {
                    out.write(buffer, 0, n);
                    done += n;
                    progress.update(done, total, item.path);
                }
            }
            if (!part.renameTo(target)) throw new IOException("Cannot write " + item.path);
        }
        if (!marker.delete()) throw new IOException("Cannot finish the copy.");
    }

    private static void list(ContentResolver resolver, Uri tree, String id, String path, List<Item> out)
            throws IOException {
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
        String[] columns = {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME,
            Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE};
        try (Cursor c = resolver.query(children, columns, null, null, null)) {
            if (c == null) throw new IOException("Cannot list " + path);
            while (c.moveToNext()) {
                String name = path + c.getString(1);
                if (Document.MIME_TYPE_DIR.equals(c.getString(2))) list(resolver, tree, c.getString(0), name + "/", out);
                else out.add(new Item(DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0)), name, c.getLong(3)));
            }
        }
    }
}
