// nexus on Android: the activity, the platform's own NativeActivity with what the NDK cannot reach (docs/android.md,
// "The activity"). Everything nexus does is libnexus.so's (src/main_android.cpp); this class only reports to it the
// facts that Java alone has:
//
// - The window's insets: under the edge-to-edge layout that targetSdk 35 enforces the window fills the screen, under
//   the status bar, the taskbar or navigation bar and the display's cutout, and only WindowInsets says where they are.
//   Each time the decor view's insets change (and once at the start), the insets of systemBars() | displayCutout() and
//   the bottom of ime() go to the window, in the window's pixels (pr/app_android.h prAppAndroidSetInsets), which lays
//   nexus out inside them as UIKit's safe area does on iOS.
//
// Two launch extras are the activity's own, for looking at the window as it would be without changing a setting of the
// device (src/android_launch.h validates both and nexus ignores them):
//   orientation  "portrait" or "landscape": setRequestedOrientation, so the window takes that orientation whatever the
//                tablet's own rotation is.
//   hide-bars    "navigation" hides the navigation bar (a tablet's taskbar), "all" the status bar too, through the
//                window's WindowInsetsController; a swipe from the edge shows them for a moment.
//
// The natives are libnexus.so's, registered by its JNI_OnLoad (main_android.cpp), which runs when this class loads the
// library; NativeActivity then opens the same library for its window.

package com.robotgamedevelopers.nexus;

import android.app.NativeActivity;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.graphics.Insets;
import android.os.BadParcelableException;
import android.os.Bundle;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;

public class NexusActivity extends NativeActivity {
    static {
        System.loadLibrary("nexus");
    }

    // The insets of the window's decor view, in the window's pixels: the system's bars and the cutout on each side,
    // and the input method's bottom (src/main_android.cpp, prAppAndroidSetInsets).
    private static native void nativeInsets(int left, int top, int right, int bottom, int ime);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        launchExtras(getIntent());
        super.onCreate(savedInstanceState);
        View decor = getWindow().getDecorView();
        decor.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override
            public WindowInsets onApplyWindowInsets(View view, WindowInsets insets) {
                reportInsets(insets);
                return view.onApplyWindowInsets(insets);
            }
        });
        // The first insets: the listener is called at the next layout, and this asks for one now.
        decor.requestApplyInsets();
        WindowInsets now = decor.getRootWindowInsets();
        if (now != null) reportInsets(now);
    }

    private static void reportInsets(WindowInsets insets) {
        Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        Insets ime = insets.getInsets(WindowInsets.Type.ime());
        nativeInsets(bars.left, bars.top, bars.right, bars.bottom, ime.bottom);
    }

    // The activity's own launch extras (above). A value it does not know is left to nexus, which refuses it.
    private void launchExtras(Intent intent) {
        if (intent == null) return;
        final String orientation;
        final String hide;
        try {
            orientation = intent.getStringExtra("orientation");
            hide = intent.getStringExtra("hide-bars");
        } catch (BadParcelableException | IllegalArgumentException ignored) {
            // An untrusted external Intent with an unparcelable Bundle must not crash onCreate; native readIntentExtras
            // refuses malformed launch bundles cleanly.
            return;
        }
        if ("portrait".equals(orientation)) {
            setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT);
        } else if ("landscape".equals(orientation)) {
            setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
        }
        if ("navigation".equals(hide) || "all".equals(hide)) {
            getWindow().getDecorView().post(new Runnable() {
                @Override
                public void run() {
                    WindowInsetsController controller = getWindow().getInsetsController();
                    if (controller == null) return;
                    controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                    controller.hide("all".equals(hide) ? WindowInsets.Type.systemBars()
                                                       : WindowInsets.Type.navigationBars());
                }
            });
        }
    }
}
