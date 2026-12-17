package app.rive.evi;

import android.app.NativeActivity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.view.SurfaceHolder;
import java.util.ArrayList;

// NativeActivity drops the intents a running activity is sent, so an app
// that names this activity (launchMode singleTask) gets their links too.
//
// It can also keep the system splash up while the app's first frames are
// still blank: the splash leaves once the window reports its first draw,
// which an app with holdSplash in its meta-data holds back until it calls
// evi::android::releaseSplash().
public class EviActivity extends NativeActivity {
    private boolean splashHeld;
    // Every redraw asked for meanwhile (a turn, a resize), each to finish.
    private final ArrayList<Runnable> splashDrawn = new ArrayList<>();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        try {
            Bundle meta = getPackageManager()
                    .getActivityInfo(getComponentName(), PackageManager.GET_META_DATA)
                    .metaData;
            splashHeld = meta != null && meta.getBoolean("app.rive.evi.holdSplash");
        } catch (PackageManager.NameNotFoundException e) {
            // This activity is always in its own package.
        }
        super.onCreate(savedInstanceState);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        String link = intent.getDataString();
        if (link != null) {
            onOpenLink(link);
        }
    }

    @Override
    public void surfaceRedrawNeededAsync(SurfaceHolder holder, Runnable drawingFinished) {
        if (!splashHeld) {
            super.surfaceRedrawNeededAsync(holder, drawingFinished);
            return;
        }
        surfaceRedrawNeeded(holder);
        splashDrawn.add(drawingFinished);
    }

    // From the app's render thread.
    void releaseSplash() {
        runOnUiThread(() -> {
            splashHeld = false;
            for (Runnable drawn : splashDrawn) {
                drawn.run();
            }
            splashDrawn.clear();
        });
    }

    private static native void onOpenLink(String link);
}
