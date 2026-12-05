package com.alexbatalov.falloutce;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.ProgressDialog;
import android.content.ContentResolver;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;

import androidx.documentfile.provider.DocumentFile;

import java.io.File;
import java.util.Locale;

public class ImportActivity extends Activity {
    private static final int IMPORT_REQUEST_CODE = 1;

    private boolean russian() {
        return Locale.getDefault().getLanguage().equals("ru");
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        showIntro();
    }

    // Coop: say first what to pick -- the system's folder picker itself tells nothing.
    private void showIntro() {
        new AlertDialog.Builder(this)
            .setTitle(russian() ? "Файлы игры" : "Game files")
            .setMessage(russian()
                ? "Выберите папку с игрой (в ней лежат MASTER.DAT и CRITTER.DAT, например Download/Fallout) и нажмите «Использовать эту папку». Файлы скопируются один раз, это может занять несколько минут."
                : "Pick the game folder (the one with MASTER.DAT and CRITTER.DAT, e.g. Download/Fallout) and tap \"Use this folder\". The files are copied once; it can take a few minutes.")
            .setCancelable(false)
            .setPositiveButton(russian() ? "Выбрать папку" : "Pick folder", (d, w) -> openPicker())
            .setNegativeButton(russian() ? "Выход" : "Exit", (d, w) -> finish())
            .show();
    }

    private void openPicker() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        startActivityForResult(intent, IMPORT_REQUEST_CODE);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent resultData) {
        if (requestCode == IMPORT_REQUEST_CODE) {
            if (resultCode == Activity.RESULT_OK && resultData != null) {
                final Uri treeUri = resultData.getData();
                if (treeUri != null) {
                    final DocumentFile treeDocument = DocumentFile.fromTreeUri(this, treeUri);
                    if (treeDocument != null) {
                        findAndCopy(treeDocument);
                        return;
                    }
                }
            }
            showIntro();
        } else {
            super.onActivityResult(requestCode, resultCode, resultData);
        }
    }

    private void showError(String message) {
        new AlertDialog.Builder(this)
            .setTitle(russian() ? "Не получилось" : "That didn't work")
            .setMessage(message)
            .setCancelable(false)
            .setPositiveButton(russian() ? "Выбрать папку" : "Pick folder", (d, w) -> openPicker())
            .setNegativeButton(russian() ? "Выход" : "Exit", (d, w) -> finish())
            .show();
    }

    private void findAndCopy(DocumentFile treeDocument) {
        ProgressDialog dialog = createProgressDialog();
        dialog.setMessage(russian() ? "Ищу MASTER.DAT…" : "Looking for MASTER.DAT…");
        dialog.show();

        new Thread(() -> {
            final DocumentFile gameFolder = FileUtils.findGameFolder(treeDocument, 3);
            if (gameFolder == null) {
                runOnUiThread(() -> {
                    dialog.dismiss();
                    showError(russian()
                        ? "В этой папке нет MASTER.DAT и CRITTER.DAT. Выберите папку Fallout из архива (там, где лежат эти файлы)."
                        : "This folder has no MASTER.DAT and CRITTER.DAT. Pick the Fallout folder from the archive (the one holding them).");
                });
                return;
            }

            ContentResolver contentResolver = getContentResolver();
            File externalFilesDir = getExternalFilesDir(null);
            final boolean ok = FileUtils.copyRecursively(contentResolver, gameFolder, externalFilesDir,
                (name, bytes) -> runOnUiThread(() -> dialog.setMessage(
                    (russian() ? "Копирую: " : "Copying: ") + name + "\n" + (bytes >> 20) + " MB")));

            runOnUiThread(() -> {
                dialog.dismiss();
                if (ok && FileUtils.hasGameFiles(externalFilesDir)) {
                    startMainActivity();
                    finish();
                } else {
                    final String what = FileUtils.lastError != null ? "\n\n(" + FileUtils.lastError + ")" : "";
                    showError((russian()
                        ? "Не удалось скопировать файлы. Обычно на телефоне не хватает места: нужно около 3 ГБ свободных (или возьмите версию без HD)."
                        : "The files couldn't be copied. Usually the phone is out of space: about 3 GB free is needed (or use the version without HD).")
                        + what);
                }
            });
        }).start();
    }

    private void startMainActivity() {
        Intent intent = new Intent(this, MainActivity.class);
        startActivity(intent);
    }

    private ProgressDialog createProgressDialog() {
        ProgressDialog progressDialog = new ProgressDialog(this,
            android.R.style.Theme_Material_Light_Dialog);
        progressDialog.setTitle(R.string.loading_dialog_title);
        progressDialog.setMessage(getString(R.string.loading_dialog_message));
        progressDialog.setProgressStyle(ProgressDialog.STYLE_SPINNER);
        progressDialog.setCancelable(false);

        return progressDialog;
    }
}
