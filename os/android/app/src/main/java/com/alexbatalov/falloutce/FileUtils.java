package com.alexbatalov.falloutce;

import android.content.ContentResolver;

import androidx.documentfile.provider.DocumentFile;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

public class FileUtils {

    // Progress of a copy, read by the import screen.
    interface Progress {
        void update(String name, long bytesCopied);
    }

    // Last error of a copy (a file that couldn't be written: usually a full phone), for the import screen.
    static volatile String lastError = null;

    private static long copiedBytes = 0;

    // The game's two big files are in this folder (any case: MASTER.DAT or master.dat).
    static boolean hasGameFiles(File dir) {
        if (dir == null) {
            return false;
        }
        final String[] names = dir.list();
        if (names == null) {
            return false;
        }
        boolean master = false;
        boolean critter = false;
        for (final String name : names) {
            if (name.equalsIgnoreCase("master.dat")) {
                master = new File(dir, name).length() > 0;
            } else if (name.equalsIgnoreCase("critter.dat")) {
                critter = new File(dir, name).length() > 0;
            }
        }
        return master && critter;
    }

    static boolean hasGameFiles(DocumentFile dir) {
        boolean master = false;
        boolean critter = false;
        for (final DocumentFile file : dir.listFiles()) {
            final String name = file.getName();
            if (name == null || !file.isFile()) {
                continue;
            }
            if (name.equalsIgnoreCase("master.dat")) {
                master = true;
            } else if (name.equalsIgnoreCase("critter.dat")) {
                critter = true;
            }
        }
        return master && critter;
    }

    // The folder with MASTER.DAT: the picked one, or one inside it (up to three levels: a friend may pick
    // "Fallout Extreme v1.1" or "Android" instead of the "Fallout" folder in it). Null when there is none.
    static DocumentFile findGameFolder(DocumentFile dir, int depth) {
        if (hasGameFiles(dir)) {
            return dir;
        }
        if (depth <= 0) {
            return null;
        }
        for (final DocumentFile child : dir.listFiles()) {
            if (child.isDirectory()) {
                final DocumentFile found = findGameFolder(child, depth - 1);
                if (found != null) {
                    return found;
                }
            }
        }
        return null;
    }

    static boolean copyRecursively(ContentResolver contentResolver, DocumentFile src, File dest, Progress progress) {
        copiedBytes = 0;
        lastError = null;
        return copyTree(contentResolver, src, dest, progress);
    }

    private static boolean copyTree(ContentResolver contentResolver, DocumentFile src, File dest, Progress progress) {
        final DocumentFile[] documentFiles = src.listFiles();
        for (final DocumentFile documentFile : documentFiles) {
            final String name = documentFile.getName();
            if (name == null) {
                continue;
            }
            if (documentFile.isFile()) {
                if (!copyFile(contentResolver, documentFile, new File(dest, name), progress)) {
                    return false;
                }
            } else if (documentFile.isDirectory()) {
                final File subdirectory = new File(dest, name);
                if (!subdirectory.exists()) {
                    subdirectory.mkdirs();
                }

                if (!copyTree(contentResolver, documentFile, subdirectory, progress)) {
                    return false;
                }
            }
        }
        return true;
    }

    private static boolean copyFile(ContentResolver contentResolver, DocumentFile src, File dest, Progress progress) {
        // A file already copied whole (an earlier import that stopped part-way) is kept.
        if (dest.exists() && src.length() > 0 && dest.length() == src.length()) {
            copiedBytes += dest.length();
            return true;
        }
        try (InputStream inputStream = contentResolver.openInputStream(src.getUri());
             OutputStream outputStream = new FileOutputStream(dest)) {
            if (inputStream == null) {
                lastError = src.getName();
                return false;
            }
            final byte[] buffer = new byte[1 << 20];
            int bytesRead;
            long sinceUpdate = 0;
            while ((bytesRead = inputStream.read(buffer)) != -1) {
                outputStream.write(buffer, 0, bytesRead);
                copiedBytes += bytesRead;
                sinceUpdate += bytesRead;
                if (progress != null && sinceUpdate >= (8 << 20)) {
                    sinceUpdate = 0;
                    progress.update(src.getName(), copiedBytes);
                }
            }
        } catch (IOException e) {
            e.printStackTrace();
            lastError = src.getName() + ": " + e.getMessage();
            dest.delete();
            return false;
        }
        if (progress != null) {
            progress.update(src.getName(), copiedBytes);
        }
        return true;
    }
}
