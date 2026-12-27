package org.halo2recomp.game;

import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import java.io.File;

/* Voice packs (the menu's Game page): the player picks the image of their own Halo 2 disc of another region and
 * installer/halo2_voices.c (app_setup.c, libh2setup.so) copies its campaign voices into <install>/Voices/<Language>.
 * Runs in a process of its own (AndroidManifest.xml ":voices"); Cancel ends it, and the unfinished copy with it. The
 * result ("lang", h2_lang.h's index) goes back to MainActivity, which sets the language and offers the restart. Its texts
 * come translated from MainActivity (VOICE_TEXT). */
public class VoicesActivity extends DiscActivity {
    static native int nativeRun(String installDir, int fd, String lang);
    static native String nativeProgress();

    private static final int PICK = 1;
    private static final String[] CODES = { "en", "ja", "de", "fr", "es", "it", "ko", "zh" };
    private static final String[] DIRS = { "English", "Japanese", "German", "French", "Spanish", "Italian", "Korean", "Chinese" };
    private static final int T_TITLE = 0, T_ABOUT = 1, T_CHOOSE = 2, T_CANCEL = 3, T_COPYING = 4, T_ASK = 5, T_ENGLISH = 6,
            T_NOT_HALO = 7, T_SPACE = 8, T_UNREADABLE = 9, T_NO_PICKER = 10;

    private String[] mText;
    private String mInstall;
    private Uri mDisc;
    private LinearLayout mChoices;
    private Button mChoose;
    private volatile boolean mRunning;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        mText = getIntent().getStringArrayExtra("text");
        mInstall = getIntent().getStringExtra("install");
        if (mText == null || mText.length <= T_NO_PICKER || mInstall == null || mInstall.isEmpty()) { finish(); return; }
        System.loadLibrary("h2setup");
        mChoose = button(mText[T_CHOOSE], this::pick);
        LinearLayout col = build(mText[T_TITLE], mText[T_ABOUT], mChoose, button(mText[T_CANCEL], this::cancel));
        mChoices = new LinearLayout(this);
        android.widget.HorizontalScrollView hs = new android.widget.HorizontalScrollView(this);
        hs.addView(mChoices);
        col.addView(hs);
        mChoose.requestFocus();
    }

    private void pick() {
        if (mRunning) return;
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");                       /* .iso has no reliable MIME type */
        try { startActivityForResult(i, PICK); }
        catch (Exception e) { mError.setText(mText[T_NO_PICKER]); }
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req != PICK || res != RESULT_OK || data == null || data.getData() == null) return;
        mDisc = data.getData();
        run("");
    }

    private void run(final String lang) {
        if (mRunning || mDisc == null) return;
        mRunning = true;
        mError.setText("");
        mChoices.removeAllViews();
        mChoose.setEnabled(false);
        mChoose.setAlpha(0.4f);
        mBar.setProgress(0);
        mBar.setVisibility(View.VISIBLE);
        mStatus.setText(mText[T_COPYING]);
        new Thread(() -> {
            int r;
            try (ParcelFileDescriptor f = getContentResolver().openFileDescriptor(mDisc, "r")) {
                r = nativeRun(mInstall, f.getFd(), lang);
            } catch (Exception e) {
                r = 2;
            }
            final int code = r;
            runOnUiThread(() -> finished(code));
        }, "h2voices").start();
        mBar.postDelayed(new Runnable() {
            @Override public void run() {
                if (!mRunning) return;
                String[] p = nativeProgress().split("\n", -1);
                try {
                    int m = Integer.parseInt(p[0]);
                    mBar.setProgress(m);
                    int l = index(p.length > 1 ? p[1] : "");
                    mStatus.setText(mText[T_COPYING] + "  " + (l >= 0 ? SettingsMenu.LANG_NAMES[l] + "  " : "") + m / 10 + "%");
                } catch (Exception e) { }
                mBar.postDelayed(this, 250);
            }
        }, 250);
    }

    private static int index(String code) {
        for (int i = 0; i < CODES.length; i++) if (CODES[i].equals(code)) return i;
        return -1;
    }

    private void finished(int code) {
        mRunning = false;
        String[] p = nativeProgress().split("\n", -1);
        if (code == 0) {
            setResult(RESULT_OK, new Intent().putExtra("lang", index(p.length > 1 ? p[1] : "")));
            finish();
            return;
        }
        mBar.setVisibility(View.GONE);
        mStatus.setText("");
        mChoose.setEnabled(true);
        mChoose.setAlpha(1f);
        if (code == 7) {                        /* another region's disc: the player says which language it speaks */
            mStatus.setText(mText[T_ASK]);
            for (int i = 1; i < CODES.length; i++) {
                final String c = CODES[i];
                Button b = button(SettingsMenu.LANG_NAMES[i], () -> run(c));
                mChoices.addView(b);
                if (i == 1) b.requestFocus();
            }
            return;
        }
        mError.setText(mText[code == 8 ? T_ENGLISH : code == 3 || code == 4 ? T_NOT_HALO : code == 6 ? T_SPACE : T_UNREADABLE]);
        mChoose.requestFocus();
    }

    /* the unfinished copy goes too: its folder has the .part name until it is whole */
    private void cancel() {
        final boolean running = mRunning;
        setResult(RESULT_CANCELED);
        finish();
        if (!running) return;
        for (String d : DIRS) {
            File[] f = new File(mInstall, "Voices/" + d + ".part").listFiles();
            for (int i = 0; f != null && i < f.length; i++) f[i].delete();
            new File(mInstall, "Voices/" + d + ".part").delete();
        }
        mBar.postDelayed(() -> android.os.Process.killProcess(android.os.Process.myPid()), 300);
    }

    @Override
    public void onBackPressed() { if (!mRunning) super.onBackPressed(); }     /* Cancel stops a copy */
}
