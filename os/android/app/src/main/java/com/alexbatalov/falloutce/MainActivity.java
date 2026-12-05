package com.alexbatalov.falloutce;

import android.content.Intent;
import android.os.Bundle;

import org.libsdl.app.SDLActivity;

import java.io.File;

public class MainActivity extends SDLActivity {
    private boolean noExit = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        // Coop: the game files are copied once into the app's own folder (ImportActivity). Their names may be
        // in capitals (MASTER.DAT) -- the check ignores case; with them missing the folder picker opens again.
        final File externalFilesDir = getExternalFilesDir(null);
        if (!FileUtils.hasGameFiles(externalFilesDir)) {
            final Intent intent = new Intent(this, ImportActivity.class);
            startActivity(intent);

            noExit = true;
            finish();
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();

        if (!noExit) {
            // Needed to make sure libc calls exit handlers, which releases
            // in-game resources.
            System.exit(0);
        }
    }

    @Override
    protected String[] getLibraries() {
        return new String[]{
            "fallout-ce",
        };
    }
}
