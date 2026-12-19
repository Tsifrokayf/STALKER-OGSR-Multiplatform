package com.ogsr.online;

import android.content.Context;
import android.net.Uri;

import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Streaming ZIP archive importer with zip-slip protection for game data (.db*, .sq_*, gamedata/) and mods.
 */
public final class ZipImporter {

    public interface Listener {
        void onProgress(int filesExtracted, long bytesExtracted, String currentName);
        boolean isCancelled();
    }

    private ZipImporter() {}

    public static int importZip(Context ctx, Uri uri, File destRoot, Listener listener) throws IOException {
        if (!destRoot.exists() && !destRoot.mkdirs()) {
            throw new IOException("Cannot create destination directory: " + destRoot.getAbsolutePath());
        }
        String canonicalRoot = destRoot.getCanonicalPath() + File.separator;
        int extracted = 0;
        long totalBytes = 0;
        byte[] buf = new byte[65536];

        try (InputStream raw = ctx.getContentResolver().openInputStream(uri)) {
            if (raw == null) {
                throw new IOException("Unable to open input stream for URI: " + uri);
            }
            try (ZipInputStream zis = new ZipInputStream(new BufferedInputStream(raw, 65536))) {
                ZipEntry entry;
                while ((entry = zis.getNextEntry()) != null) {
                    if (listener != null && listener.isCancelled()) {
                        break;
                    }
                    String name = entry.getName().replace('\\', '/');
                    while (name.startsWith("/")) name = name.substring(1);
                    if (name.isEmpty() || name.contains("..")) {
                        zis.closeEntry();
                        continue;
                    }
                    // Strip a single top-level wrapper folder if it wraps gamedata/ or .db*
                    File outFile = new File(destRoot, name);
                    if (!outFile.getCanonicalPath().startsWith(canonicalRoot)) {
                        zis.closeEntry();
                        continue;
                    }
                    if (entry.isDirectory()) {
                        outFile.mkdirs();
                    } else {
                        File parent = outFile.getParentFile();
                        if (parent != null && !parent.exists()) parent.mkdirs();
                        try (FileOutputStream fos = new FileOutputStream(outFile)) {
                            int n;
                            while ((n = zis.read(buf)) > 0) {
                                if (listener != null && listener.isCancelled()) {
                                    break;
                                }
                                fos.write(buf, 0, n);
                                totalBytes += n;
                            }
                        }
                        extracted++;
                        if (listener != null) {
                            listener.onProgress(extracted, totalBytes, name);
                        }
                    }
                    zis.closeEntry();
                }
            }
        }
        return extracted;
    }
}
