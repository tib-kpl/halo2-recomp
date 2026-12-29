package org.halo2recomp.game;

import android.content.ClipData;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.text.InputType;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import java.io.File;
import java.io.FileInputStream;
import java.util.ArrayList;

/* The Xbox Live page (the menu's Online page opens it): the player's own console identity, from their backup files or a
 * PC install's data folder, and their Insignia account (Identity.java). The game is closed while it is open
 * (RestartActivity goes from one to the other), as it reads the identity at its start and signs the saves with it.
 * A process of its own without the game's library, so its texts come along in the menu's language. */
public class IdentityActivity extends DiscActivity {
    private static final int PICK_FILES = 1, PICK_FOLDER = 2, RECOVER = 3;
    private static final int T_TITLE = 0, T_ABOUT = 1, T_FILES = 2, T_FOLDER = 3, T_RECOVER = 4, T_START = 5, T_EEPROM = 6,
            T_READ = 7, T_BAD = 8, T_PROOF = 9, T_LOCKED = 10, T_VERIFIED = 11, T_WRONG_KEY = 12, T_ACCOUNTS = 13,
            T_NO_ACCOUNT = 14, T_OTHERS = 15, T_NOTHING = 16, T_NOT_SAVED = 17, T_TAG = 18, T_NUMBER = 19, T_ENTER = 20,
            T_FETCHING = 21, T_DONE = 22, T_LOGON = 23, T_TIMEOUT = 24, T_REFUSED = 25, T_FULL = 26, T_FAILED = 27,
            T_CANCEL = 28, T_READING = 29, T_NO_PICKER = 30;
    static final int TEXTS = 31;

    private String[] mText;
    private String mInstall;
    private Identity mId;
    private Button mFiles, mFolder, mRecover, mStart;
    private File mResult;
    private volatile boolean mRunning;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        mText = getIntent().getStringArrayExtra("text");
        mInstall = getIntent().getStringExtra("install");
        if (mText == null || mText.length < TEXTS || mInstall == null || mInstall.isEmpty()) { start(); return; }
        mResult = new File(getCacheDir(), "recovery");
        mId = new Identity(new File(mInstall));
        mFiles = button(mText[T_FILES], () -> pick(PICK_FILES));
        mFolder = button(mText[T_FOLDER], () -> pick(PICK_FOLDER));
        mRecover = button(mText[T_RECOVER], this::askRecover);
        mStart = button(mText[T_START], this::start);
        build(mText[T_TITLE], mText[T_ABOUT], mFiles, mFolder, mRecover, mStart);
        show("");
        (mId.saved() ? mStart : mFiles).requestFocus();
    }

    @Override public void onBackPressed() { if (!mRunning) start(); }

    private void start() {
        Intent i = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (i != null) startActivity(i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        finish();
    }

    private void enable(boolean on) {
        for (Button b : new Button[] { mFiles, mFolder, mRecover, mStart }) {
            boolean e = on && (b != mRecover || mId.saved());
            b.setEnabled(e);
            b.setAlpha(e ? 1f : 0.4f);
        }
    }

    /* where things stand, and what went wrong */
    private void show(String error) {
        StringBuilder b = new StringBuilder();
        b.append(mId.hasEeprom() ? mText[T_READ] + " ..." + mId.serialEnd() : mText[T_EEPROM]).append("\n\n");
        b.append(mText[mId.saved() ? T_VERIFIED : T_PROOF]);
        if (mId.saved()) {
            ArrayList<String> tags = mId.gamertags();
            b.append("\n\n").append(tags.isEmpty() ? mText[T_NO_ACCOUNT] : mText[T_ACCOUNTS] + " " + String.join(", ", tags));
        }
        mStatus.setText(b);
        mError.setText(error);
        enable(true);
    }

    private void pick(int what) {
        if (mRunning) return;
        Intent i = new Intent(what == PICK_FILES ? Intent.ACTION_OPEN_DOCUMENT : Intent.ACTION_OPEN_DOCUMENT_TREE);
        if (what == PICK_FILES) {
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        }
        try { startActivityForResult(i, what); }
        catch (Exception e) { mError.setText(mText[T_NO_PICKER]); }
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (mId == null) return;
        if (req == RECOVER) { recovered(); return; }
        if (res != RESULT_OK || data == null || mRunning) return;
        final ArrayList<Uri> files = new ArrayList<>();
        final Uri tree = req == PICK_FOLDER ? data.getData() : null;
        ClipData c = data.getClipData();
        if (tree == null) {
            for (int i = 0; c != null && i < c.getItemCount(); i++) files.add(c.getItemAt(i).getUri());
            if (c == null && data.getData() != null) files.add(data.getData());
        }
        mRunning = true;
        enable(false);
        mError.setText("");
        mStatus.setText(mText[T_READING]);
        new Thread(() -> {
            String e;
            try {
                if (tree != null) folder(tree, DocumentsContract.getTreeDocumentId(tree), 0, files);
                e = take(files);
            } catch (Exception x) { e = mText[T_NOTHING]; }
            final String error = e;
            runOnUiThread(() -> { mRunning = false; show(error); });
        }, "h2identity").start();
    }

    /* the identity's files in a folder: a PC install's data folder, the install itself, or a folder of backups */
    private void folder(Uri tree, String id, int depth, ArrayList<Uri> out) {
        ArrayList<String> dirs = new ArrayList<>();
        try (android.database.Cursor c = getContentResolver().query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, id),
                new String[] { DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                        DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE }, null, null, null)) {
            while (c != null && c.moveToNext()) {
                String name = String.valueOf(c.getString(1)).toLowerCase(java.util.Locale.ROOT);
                long size = c.getLong(3);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    if (depth == 0 ? name.equals("data") || name.equals("identity") : name.equals("identity")) dirs.add(c.getString(0));
                } else if (out.size() < 64 && (name.endsWith(".bin") || name.endsWith(".txt") || name.endsWith(".rom"))
                        && size > 0 && size <= Identity.MAX_FILE && !name.contains("before"))
                    out.add(DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0)));
            }
        }
        if (depth < 2) for (String d : dirs) folder(tree, d, depth + 1, out);
    }

    /* what the files are, then the check and the saving: "" or what went wrong */
    private String take(ArrayList<Uri> files) {
        boolean some = false, bad = false;
        ArrayList<byte[]> small = new ArrayList<>();
        ArrayList<Uri> large = new ArrayList<>();
        for (Uri u : files) {
            try (ParcelFileDescriptor p = getContentResolver().openFileDescriptor(u, "r")) {
                byte[] b = p == null ? new byte[0] : Identity.read(new FileInputStream(p.getFileDescriptor()), Identity.MAX_FILE);
                if (b == null) large.add(u); else small.add(b);
            } catch (Exception e) { }
        }
        for (int eeprom = 1; eeprom >= 0; eeprom--)         /* the EEPROM first: a new one drops what belonged to the old */
            for (byte[] b : small)
                if ((b.length == 256 ? 1 : 0) == eeprom) {
                    int k = mId.add(b);
                    some |= k != Identity.NONE && k != Identity.EEPROM_BAD;
                    bad |= k == Identity.EEPROM_BAD;
                }
        for (Uri u : large)
            try (ParcelFileDescriptor p = getContentResolver().openFileDescriptor(u, "r");
                 FileInputStream in = new FileInputStream(p.getFileDescriptor())) {
                some |= mId.addDrive(in.getChannel()) != Identity.NONE;
            } catch (Exception e) { }
        if (bad) return mText[T_BAD];
        if (!some) return mText[T_NOTHING];
        if (!mId.verify()) return !mId.hasEeprom() || !mId.hasProof() ? "" : mText[mId.wrongKey() ? T_WRONG_KEY : T_LOCKED];
        if (!mId.saveIdentity()) return mText[T_NOT_SAVED];
        int r = mId.saveAccounts();
        return r == -1 ? mText[T_OTHERS] : r == -2 ? mText[T_NOT_SAVED] : "";
    }

    /* ---- an account from Insignia (RecoverActivity runs the game for it) ---- */
    private EditText field(String hint, int type) {
        EditText e = new EditText(this);
        e.setHint(hint);
        e.setSingleLine(true);
        e.setInputType(type);           /* after setSingleLine, which would show the number again */
        e.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
        return e;
    }

    private void askRecover() {
        if (mRunning || !mId.saved()) return;
        final EditText tag = field(mText[T_TAG], InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        final EditText number = field(mText[T_NUMBER], InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_VARIATION_PASSWORD);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(20), dp(8), dp(20), 0);
        col.addView(tag);
        col.addView(number);
        new android.app.AlertDialog.Builder(this).setTitle(mText[T_RECOVER]).setView(col)
                .setPositiveButton(android.R.string.ok, (d, w) -> {
                    String t = tag.getText().toString().trim(), n = number.getText().toString().replaceAll("[^0-9]", "");
                    if (!t.matches("[ -~]{1,15}") || n.length() != 16) { mError.setText(mText[T_ENTER]); return; }
                    mResult.delete();
                    mId.backupAccounts();
                    mError.setText("");
                    startActivityForResult(new Intent(this, RecoverActivity.class).putExtra("tag", t).putExtra("number", n)
                            .putExtra("result", mResult.getPath()).putExtra("text", mText[T_FETCHING])
                            .putExtra("cancel", mText[T_CANCEL]), RECOVER);
                })
                .setNegativeButton(mText[T_CANCEL], null).show();
    }

    /* the game's process has ended: its answer (h2_account.h's numbers) */
    private void recovered() {
        byte[] b = Identity.read(mResult);
        int r = 19;
        if (b != null) try { r = Integer.parseInt(new String(b, java.nio.charset.StandardCharsets.US_ASCII).trim()); } catch (NumberFormatException e) { }
        mResult.delete();
        show(r == 0 ? "" : mText[r == 11 ? T_LOGON : r == 12 ? T_TIMEOUT : r == 13 ? T_REFUSED : r == 14 ? T_NOT_SAVED
                : r == 15 ? T_FULL : T_FAILED]);
        if (r == 0) {
            mStatus.setText(mText[T_DONE] + "\n\n" + mStatus.getText());
            mStart.requestFocus();
        }
    }
}
