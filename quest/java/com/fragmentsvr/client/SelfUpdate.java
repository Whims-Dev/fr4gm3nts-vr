package com.fragmentsvr.client;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInstaller;
import android.os.Build;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.io.OutputStream;

// Installs a newer copy of this app from a file the app already has (the Quest app updating
// itself, without a cable). Called from native code (main.cpp), which decides when.
//
// As few taps as Android allows:
//  - The very first time, while the app is open: Android's own installer asks to allow
//    "install unknown apps" for this app, then shows its Install prompt. Installing closes
//    the app, so it has to be opened again once.
//  - After that the app is its own installer of record and Android lets it update itself
//    without asking (USER_ACTION_NOT_REQUIRED, UPDATE_PACKAGES_WITHOUT_USER_ACTION, API 33+).
//    Those updates wait until the app is left, so nobody sees it close: the next launch is
//    simply the new version. (Reopening it afterwards isn't possible: Android blocks a closed
//    app from starting an activity.)
public final class SelfUpdate {
    static final String TAG = "FVRUpdate";
    private static final String ACTION = "com.fragmentsvr.client.SELF_UPDATE_STATUS";

    private SelfUpdate() {}

    // This app's Android versionCode (what the PC compares its copy against), 0 = unknown.
    public static int versionCode(Activity activity) {
        try {
            return activity.getPackageManager().getPackageInfo(activity.getPackageName(), 0).versionCode;
        } catch (Throwable t) {
            return 0;
        }
    }

    // Android will install without asking (so it can be done in the background).
    public static boolean canInstallSilently(Activity activity) {
        try {
            // An app updating itself qualifies whoever installed it (tested: a USB-installed copy
            // updated itself without a prompt), once "install unknown apps" is allowed.
            return Build.VERSION.SDK_INT >= 31 && activity.getPackageManager().canRequestPackageInstalls();
        } catch (Throwable t) {
            return false;
        }
    }

    // 0 = handed to Android (installs now, or after its prompt); 2 = failed (see the log).
    public static int install(final Activity activity, String apkPath) {
        try {
            File apk = new File(apkPath);
            PackageInstaller installer = activity.getPackageManager().getPackageInstaller();
            PackageInstaller.SessionParams params = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
            params.setAppPackageName(activity.getPackageName());
            if (Build.VERSION.SDK_INT >= 31)
                params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED);
            int id = installer.createSession(params);
            PackageInstaller.Session session = installer.openSession(id);
            try (InputStream in = new FileInputStream(apk); OutputStream out = session.openWrite("base.apk", 0, apk.length())) {
                byte[] buf = new byte[1 << 16];
                for (int n; (n = in.read(buf)) > 0;)
                    out.write(buf, 0, n);
                session.fsync(out);
            }
            // If Android wants a tap (the first time), it says so with a broadcast; show its prompt.
            BroadcastReceiver receiver = new BroadcastReceiver() {
                @Override
                public void onReceive(Context c, Intent intent) {
                    int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, -999);
                    Log.i(TAG, "install status " + status + " " + intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
                    if (status != PackageInstaller.STATUS_PENDING_USER_ACTION)
                        return;
                    Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
                    if (confirm == null)
                        return;
                    confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                    try {
                        c.startActivity(confirm);
                        Log.i(TAG, "showed Android's install prompt");
                    } catch (Exception e) {
                        Log.e(TAG, "couldn't show the install prompt", e);
                    }
                }
            };
            activity.getApplicationContext().registerReceiver(receiver, new IntentFilter(ACTION));
            Intent back = new Intent(ACTION).setPackage(activity.getPackageName());
            PendingIntent pi = PendingIntent.getBroadcast(activity, id, back,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_MUTABLE);
            session.commit(pi.getIntentSender());
            session.close();
            Log.i(TAG, "session " + id + " committed (" + apk.length() + " bytes)");
            return 0;
        } catch (Throwable t) {
            Log.e(TAG, "self-install failed", t);
            return 2;
        }
    }
}
