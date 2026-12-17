package app.rive.evi;

import android.app.Activity;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

// How Android 16 and later deliver back to the app.
final class BackCallback implements OnBackInvokedCallback {
    private final Activity activity;
    private boolean registered;

    BackCallback(Activity activity) {
        this.activity = activity;
    }

    void setEnabled(boolean enabled) {
        activity.runOnUiThread(() -> {
            if (enabled == registered) {
                return;
            }
            OnBackInvokedDispatcher dispatcher = activity.getOnBackInvokedDispatcher();
            if (enabled) {
                dispatcher.registerOnBackInvokedCallback(
                        OnBackInvokedDispatcher.PRIORITY_DEFAULT, this);
            } else {
                dispatcher.unregisterOnBackInvokedCallback(this);
            }
            registered = enabled;
        });
    }

    @Override
    public void onBackInvoked() {
        onBack();
    }

    private static native void onBack();
}
