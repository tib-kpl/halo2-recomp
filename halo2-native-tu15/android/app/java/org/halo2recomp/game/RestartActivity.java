package org.halo2recomp.game;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;

/* A restart (MainActivity.askRestart), or the way from one of the app's programs to another (MainActivity.goOn: Content
 * Download, the Xbox Live page): runs in a process of its own (":restart", AndroidManifest.xml), so
 * it outlives the game's. It waits for the game's process to end (it quits by itself; ended after 5 s), opens the app
 * again from its launcher entry (SetupActivity, which goes on to the game), then ends its own process. Being an
 * activity on screen, it may start the next one (Android limits starts from the background). */
public class RestartActivity extends Activity {
    static final String EXTRA_PID = "pid", EXTRA_NEXT = "next";     /* next: the activity to open, none = the game */

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final int pid = getIntent().getIntExtra(EXTRA_PID, -1);
        new Thread(() -> {
            long until = System.currentTimeMillis() + 5000;
            while (pid > 0 && new java.io.File("/proc/" + pid).exists() && System.currentTimeMillis() < until) {
                try { Thread.sleep(100); } catch (InterruptedException e) { break; }
            }
            if (pid > 0 && new java.io.File("/proc/" + pid).exists()) android.os.Process.killProcess(pid);
            final String next = getIntent().getStringExtra(EXTRA_NEXT);
            runOnUiThread(() -> {
                /* the ended program's task: opened again it would start it a second time */
                String mine = getClass().getName();
                for (android.app.ActivityManager.AppTask t : getSystemService(android.app.ActivityManager.class).getAppTasks()) {
                    android.content.ComponentName b = t.getTaskInfo().baseActivity;
                    if (b != null && !b.getClassName().equals(mine) && t.getTaskInfo().taskId != getTaskId()) t.finishAndRemoveTask();
                }
                Intent i = next == null ? getPackageManager().getLaunchIntentForPackage(getPackageName())
                        : new Intent().setClassName(this, next).putExtra("text", getIntent().getStringArrayExtra("text"))
                                .putExtra("install", getIntent().getStringExtra("install"));
                if (i != null) {
                    i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                    startActivity(i);
                }
                finish();
                android.os.Process.killProcess(android.os.Process.myPid());
            });
        }).start();
    }
}
