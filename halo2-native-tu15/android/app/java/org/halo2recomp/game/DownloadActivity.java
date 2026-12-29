package org.halo2recomp.game;

/* Content Download: the disc's Downloader.xbe (libdownloader.so, CMakeLists.txt), with the game's own window, controls
 * and settings, in a process of its own. The game starts it (app_android.c xbox_LaunchImage) and it goes back to the
 * game the same way. */
public class DownloadActivity extends MainActivity {
    @Override protected String[] getLibraries() { return new String[] { "downloader" }; }
    @Override void launchOther() { goOn(null, null); }
}
