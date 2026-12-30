package app.rive.evi;

import android.app.Activity;
import android.os.Build;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

// A fullscreen theme leaves the navigation bar up, so this hides both.
final class SystemBars {
    static void keepHidden(Activity activity) {
        Window window = activity.getWindow();
        // Android 14 and older otherwise leave a black band beside the camera.
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams layout = window.getAttributes();
            layout.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            window.setAttributes(layout);
        }
        hide(window);
        // A dialog brings the bars back.
        window.getDecorView().getViewTreeObserver().addOnWindowFocusChangeListener(focused -> {
            if (focused) {
                hide(window);
            }
        });
    }

    private static void hide(Window window) {
        View view = window.getDecorView();
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
            view.setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
            return;
        }
        WindowInsetsController bars = window.getInsetsController();
        bars.setSystemBarsBehavior(
                WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        bars.hide(WindowInsets.Type.systemBars());
    }
}
