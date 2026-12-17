package app.rive.evi;

import android.app.Activity;
import android.text.InputType;
import android.view.View;
import android.view.ViewGroup;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

// The on-screen keyboard only opens for a view that edits text, which
// NativeActivity's own view does not, so this invisible one stands in.
final class OnScreenKeyboard extends View {
    private final InputMethodManager inputMethods;

    OnScreenKeyboard(Activity activity) {
        super(activity);
        inputMethods = activity.getSystemService(InputMethodManager.class);
        activity.addContentView(this, new ViewGroup.LayoutParams(1, 1));
    }

    // Focusable only while the app wants the keyboard: Android raises the
    // keyboard by itself for a focused text editor, such as at launch.
    void setVisible(boolean visible) {
        post(() -> {
            if (visible) {
                setFocusableInTouchMode(true);
                requestFocus();
                inputMethods.showSoftInput(this, 0);
            } else {
                inputMethods.hideSoftInputFromWindow(getWindowToken(), 0);
                setFocusable(false);
            }
        });
    }

    @Override
    public boolean onCheckIsTextEditor() {
        return true;
    }

    // A connection that is no full editor turns what the keyboard types into
    // key events, which reach evi with the hardware keyboard's. A password
    // field without suggestions has the keyboard send each letter as it is
    // typed, rather than holding back the word until it is finished.
    @Override
    public InputConnection onCreateInputConnection(EditorInfo info) {
        info.inputType = InputType.TYPE_CLASS_TEXT
                | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
                | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
        return new BaseInputConnection(this, false);
    }
}
