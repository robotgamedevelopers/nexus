// nexus on Android: the activity, the platform's own NativeActivity with what the NDK cannot reach (docs/android.md,
// "The activity"). Everything nexus does is libnexus.so's (src/main_android.cpp); this class only carries to it, and
// back, what Java alone has:
//
// - The window's insets: under the edge-to-edge layout that targetSdk 35 enforces the window fills the screen, under
//   the status bar, the taskbar or navigation bar and the display's cutout, and only WindowInsets says where they are.
//   Each time the decor view's insets change (and once at the start), the insets of systemBars() | displayCutout() and
//   the bottom of ime() go to the window, in the window's pixels (pr/app_android.h prAppAndroidSetInsets), which lays
//   nexus out inside them as UIKit's safe area does on iOS, and above the soft keyboard.
// - The hardware keyboard: attached when the configuration's keyboard is QWERTY and not hidden, read at the start and
//   at each change of configuration (the manifest takes keyboard and keyboardHidden itself), and handed to the window
//   (prAppAndroidSetHardwareKeyboard), which makes it the shared fact DeviceFacts::hardwareKeyboard: the hardware
//   keyboard is the input, and no room is kept for a soft one (owner, 2026-12-03: "i'd want to actually have the real
//   keyboard used preferentially for any tablet, or phone vs. text input").
// - The soft keyboard: a view that shows nothing, focused, is the input method's target. Its input connection hands
//   each edit to nexus (commitText, setComposingText, finishComposingText, deleteSurroundingText,
//   performEditorAction, sendKeyEvent; src/android_ime.h says what each becomes). nexus says when its prompt edits
//   text (pr/app_android.h prAppAndroidSetTextInputFn), and the input connection starts over then. The keyboard
//   comes up only when the person taps the prompt, with no hardware keyboard attached; never for the prompt's focus
//   alone, at launch, on resume or on a tab switch (src/soft_keyboard.h). It goes down when the prompt stops editing
//   or a hardware keyboard is attached; one detached leaves it down until the next tap.
// - A link: the window's link opener (src/url_opener.h handedBrowser) hands each one to openUrl, on its own thread,
//   which starts the device's browser with an ACTION_VIEW intent, as a new task: a sign-in page, a chat's link, a
//   board's. Prax's Android backend opens no URL, and the NDK cannot start an activity.
// - A hardware key's character: Prax's Android backend reports keys by position and meaning only (the NDK has no
//   keyboard layouts), so the view reads each key's character from the key event before the input method sees it
//   (onKeyPreIme, which runs once the native side has passed the key back for the input method) and hands it to nexus
//   as text; the key itself goes on to nexus as a key.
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
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.graphics.Insets;
import android.net.Uri;
import android.os.Bundle;
import android.os.SystemClock;
import android.text.Editable;
import android.text.InputType;
import android.text.Selection;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

public class NexusActivity extends NativeActivity {
    static {
        System.loadLibrary("nexus");
    }

    // The insets of the window's decor view, in the window's pixels: the system's bars and the cutout on each side,
    // and the input method's bottom (src/main_android.cpp, prAppAndroidSetInsets).
    private static native void nativeInsets(int left, int top, int right, int bottom, int ime);
    // Whether a hardware keyboard is attached (prAppAndroidSetHardwareKeyboard).
    private static native void nativeHardwareKeyboard(boolean attached);
    // A new editing session: the input method's composition starts over (android_ime.h ImeSession).
    private static native void nativeImeStart();
    // An input method's edit (android_ime.h): its text and selection go to the window, and the keys it presses come
    // back, as Android's key codes, for the input connection to send.
    private static native int[] nativeImeEdit(int edit, String text, int before, int after);
    // What a key typed, read from its key event (android_ime.h keyText), as text for the window.
    private static native boolean nativeKeyText(int unicode, boolean control, boolean alt, boolean meta);
    // Whether the soft keyboard comes up, goes down or stays (src/soft_keyboard.h softKeyboardMove): only a tap on the
    // prompt brings it, and only with no hardware keyboard.
    private static native int nativeSoftKeyboardMove(int cause, boolean hardwareKeyboard);

    // nativeImeEdit's edits.
    private static final int EDIT_COMMIT = 0;
    private static final int EDIT_COMPOSE = 1;
    private static final int EDIT_FINISH = 2;
    private static final int EDIT_DELETE = 3;
    private static final int EDIT_ACTION = 4;

    // nativeSoftKeyboardMove's causes (SoftKeyboardCause) and moves (SoftKeyboardMove), in their order.
    private static final int CAUSE_PROMPT_TAPPED = 0;
    private static final int CAUSE_EDITING_STARTED = 1;
    private static final int CAUSE_EDITING_STOPPED = 2;
    private static final int CAUSE_KEYBOARD_ATTACHED = 3;
    private static final int CAUSE_KEYBOARD_DETACHED = 4;
    private static final int CAUSE_WINDOW_RESUMED = 5;
    private static final int MOVE_SHOW = 1;
    private static final int MOVE_HIDE = 2;

    // The activity that is open, which the window's thread reaches through textInput.
    private static volatile NexusActivity open;

    private ImeView ime;
    private boolean editing;            // the prompt edits text (textInput), on the UI thread
    private boolean password;           // the active field is a password/secret (no suggestions/learning)
    private boolean hardwareKeyboard;   // a hardware keyboard is attached, on the UI thread

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        launchExtras(getIntent());
        super.onCreate(savedInstanceState);
        // NativeActivity leaves the soft keyboard's state unspecified, and on a large screen the system then brings it
        // up for the focused input view whenever the window starts or comes back. It comes up only for a tap on the
        // prompt (src/soft_keyboard.h), so the window keeps it hidden until asked.
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN |
            WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
        ime = new ImeView(this);
        addContentView(ime, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.MATCH_PARENT));
        ime.requestFocus();
        configurationIs(getResources().getConfiguration());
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
        open = this;
    }

    @Override
    protected void onDestroy() {
        if (open == this) open = null;
        super.onDestroy();
    }

    private boolean resumed;    // the activity came back, and its window has not had the focus since, on the UI thread

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
    }

    // The window's focus after a resume: the system has put back the soft keyboard it last showed, which only a tap on
    // the prompt brings (src/soft_keyboard.h), so it goes down again.
    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && resumed) {
            resumed = false;
            move(CAUSE_WINDOW_RESUMED);
        }
    }

    @Override
    public void onConfigurationChanged(Configuration configuration) {
        super.onConfigurationChanged(configuration);
        configurationIs(configuration);
    }

    private static void reportInsets(WindowInsets insets) {
        Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        Insets ime = insets.getInsets(WindowInsets.Type.ime());
        nativeInsets(bars.left, bars.top, bars.right, bars.bottom, ime.bottom);
    }

    // The hardware keyboard, from the configuration; attached or detached while the prompt edits, the soft keyboard
    // goes down or comes up to match.
    private void configurationIs(Configuration configuration) {
        boolean attached = configuration.keyboard == Configuration.KEYBOARD_QWERTY &&
            configuration.hardKeyboardHidden == Configuration.HARDKEYBOARDHIDDEN_NO;
        boolean changed = attached != hardwareKeyboard;
        hardwareKeyboard = attached;
        nativeHardwareKeyboard(attached);
        if (changed && editing) move(attached ? CAUSE_KEYBOARD_ATTACHED : CAUSE_KEYBOARD_DETACHED);
    }

    // Called by libnexus.so on the window's thread when the prompt starts or stops editing text (pr/app_android.h
    // PrAppAndroidTextInputFn): the input connection starts over, and the soft keyboard goes down when it stops; it
    // does not come up for the prompt's focus alone, only for a tap on the prompt (promptTapped).
    static void textInput(final boolean nowEditing, final boolean nowPassword) {
        final NexusActivity activity = open;
        if (activity == null) return;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                activity.editingIs(nowEditing, nowPassword);
            }
        });
    }

    private void editingIs(boolean nowEditing, boolean nowPassword) {
        boolean editingChanged = nowEditing != editing;
        boolean passwordChanged = nowPassword != password;
        if (!editingChanged && !passwordChanged) return;
        editing = nowEditing;
        password = nowPassword;
        ime.password = nowPassword;
        InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        if (editing) {
            ime.requestFocus();
            ime.text.clear();
            imm.restartInput(ime);
        } else {
            ime.text.clear();
            if (passwordChanged) imm.restartInput(ime);
        }
        if (editingChanged) move(editing ? CAUSE_EDITING_STARTED : CAUSE_EDITING_STOPPED);
    }

    // Called by libnexus.so on the window's thread when the person taps the prompt (soft_keyboard.h PromptTap): the one
    // thing that brings the soft keyboard up.
    static void promptTapped() {
        final NexusActivity activity = open;
        if (activity == null) return;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                activity.move(CAUSE_PROMPT_TAPPED);
            }
        });
    }

    // The soft keyboard moves as softKeyboardMove says for `cause`.
    private void move(int cause) {
        int m = nativeSoftKeyboardMove(cause, hardwareKeyboard);
        if (m == MOVE_SHOW) softKeyboard(true);
        else if (m == MOVE_HIDE) softKeyboard(false);
    }

    private void softKeyboard(boolean up) {
        InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        if (up) {
            ime.requestFocus();
            imm.showSoftInput(ime, 0);
        } else {
            imm.hideSoftInputFromWindow(ime.getWindowToken(), 0);
            // The window's own request too: the system restores the keyboard the window last asked for when it comes
            // back, so the request goes down with the keyboard.
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) controller.hide(WindowInsets.Type.ime());
        }
    }

    // Called by libnexus.so on its link opener's thread (src/url_opener.h handedBrowser): the device's browser opens
    // `url`, an http or https link (the opener drops every other scheme), in a task of its own. True when the system
    // took it; false with no activity open, no browser installed, or a refusal.
    static boolean openUrl(String url) {
        final NexusActivity activity = open;
        if (activity == null || url == null) return false;
        Intent view = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
        view.addCategory(Intent.CATEGORY_BROWSABLE);
        view.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            activity.startActivity(view);
            return true;
        } catch (ActivityNotFoundException | SecurityException e) {
            return false;
        }
    }

    // The activity's own launch extras (above). A value it does not know is left to nexus, which refuses it.
    private void launchExtras(Intent intent) {
        if (intent == null) return;
        String orientation = intent.getStringExtra("orientation");
        if ("portrait".equals(orientation)) {
            setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT);
        } else if ("landscape".equals(orientation)) {
            setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
        }
        final String hide = intent.getStringExtra("hide-bars");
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

    // Sends the keys an edit pressed, each a press and a release, through the window as the input method's own keys
    // are (BaseInputConnection.sendKeyEvent): they reach nexus through Prax's key table, as a hardware key does.
    static void sendKeys(BaseInputConnection connection, int[] keys) {
        if (keys == null) return;
        for (int keycode : keys) {
            long now = SystemClock.uptimeMillis();
            connection.sendKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_DOWN, keycode, 0, 0,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, KeyEvent.FLAG_SOFT_KEYBOARD | KeyEvent.FLAG_KEEP_TOUCH_MODE));
            connection.sendKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_UP, keycode, 0, 0,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, KeyEvent.FLAG_SOFT_KEYBOARD | KeyEvent.FLAG_KEEP_TOUCH_MODE));
        }
    }

    // A key's character, as text for the window (android_ime.h keyText): true if it typed one.
    static boolean keyText(KeyEvent event) {
        return nativeKeyText(event.getUnicodeChar(), event.isCtrlPressed(), event.isAltPressed(), event.isMetaPressed());
    }

    // The input method's target: focusable, draws nothing, and takes no touches (the native window takes every motion
    // event first).
    static final class ImeView extends View {
        // The text the input method has typed in this editing session, so that it can read around the caret
        // (getTextBeforeCursor, for its autocorrect and its capitals). Prax's text input hook gives nexus's own text
        // nothing of the prompt's text, so this is what the input method edited since the prompt started editing.
        final Editable text = Editable.Factory.getInstance().newEditable("");
        boolean password;

        ImeView(Context context) {
            super(context);
            setFocusable(true);
            setFocusableInTouchMode(true);
            setWillNotDraw(true);
        }

        @Override
        public boolean onCheckIsTextEditor() {
            return true;
        }

        @Override
        public InputConnection onCreateInputConnection(EditorInfo info) {
            if (password) {
                info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD |
                    InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
                info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN |
                    EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING | EditorInfo.IME_ACTION_NONE;
            } else {
                info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE |
                    InputType.TYPE_TEXT_FLAG_AUTO_CORRECT | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES;
                info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN |
                    EditorInfo.IME_ACTION_NONE;
            }
            info.initialSelStart = Selection.getSelectionStart(text);
            info.initialSelEnd = Selection.getSelectionEnd(text);
            nativeImeStart();
            return new Connection(this);
        }

        // A hardware key's character, before the input method sees the key; the key goes on as it came.
        @Override
        public boolean onKeyPreIme(int keyCode, KeyEvent event) {
            if ((event.getFlags() & KeyEvent.FLAG_SOFT_KEYBOARD) != 0) return false;
            if (event.getAction() == KeyEvent.ACTION_DOWN) {
                keyText(event);
            } else if (event.getAction() == KeyEvent.ACTION_MULTIPLE && keyCode == KeyEvent.KEYCODE_UNKNOWN &&
                    event.getCharacters() != null) {
                // Characters no key types (a string the system injects whole): text as they are.
                nativeImeEdit(EDIT_COMMIT, event.getCharacters(), 0, 0);
                return true;
            }
            return false;
        }
    }

    // The input connection: each edit keeps the copy of the text (BaseInputConnection's own editable), then goes to
    // nexus (android_ime.h), which types its text and returns the keys to press.
    static final class Connection extends BaseInputConnection {
        private final ImeView view;

        Connection(ImeView view) {
            super(view, true);
            this.view = view;
        }

        @Override
        public Editable getEditable() {
            return view.text;
        }

        @Override
        public boolean commitText(CharSequence text, int newCursorPosition) {
            super.commitText(text, newCursorPosition);
            sendKeys(this, nativeImeEdit(EDIT_COMMIT, text.toString(), 0, 0));
            return true;
        }

        @Override
        public boolean setComposingText(CharSequence text, int newCursorPosition) {
            super.setComposingText(text, newCursorPosition);
            sendKeys(this, nativeImeEdit(EDIT_COMPOSE, text.toString(), 0, 0));
            return true;
        }

        @Override
        public boolean finishComposingText() {
            super.finishComposingText();
            sendKeys(this, nativeImeEdit(EDIT_FINISH, "", 0, 0));
            return true;
        }

        // In UTF-16 units, as the input method counts; nexus deletes characters, so each side is counted in code
        // points in the copy before the copy changes (as far as the copy reaches; beyond it, a unit is a character).
        @Override
        public boolean deleteSurroundingText(int beforeLength, int afterLength) {
            Editable t = view.text;
            int caret = Math.max(Selection.getSelectionStart(t), 0);
            int end = Math.max(Selection.getSelectionEnd(t), caret);
            int beforeCopy = Math.min(beforeLength, caret);
            int afterCopy = Math.min(afterLength, t.length() - end);
            int before = Character.codePointCount(t, caret - beforeCopy, caret) + (beforeLength - beforeCopy);
            int after = Character.codePointCount(t, end, end + afterCopy) + (afterLength - afterCopy);
            super.deleteSurroundingText(beforeLength, afterLength);
            sendKeys(this, nativeImeEdit(EDIT_DELETE, "", before, after));
            return true;
        }

        @Override
        public boolean performEditorAction(int editorAction) {
            sendKeys(this, nativeImeEdit(EDIT_ACTION, "", 0, 0));
            return true;
        }

        // A key the input method sends: one that types a character (some send digits as keys) is text, kept in the
        // copy, and its release goes nowhere; any other key goes through the window as a key.
        private int typedKey = KeyEvent.KEYCODE_UNKNOWN;

        @Override
        public boolean sendKeyEvent(KeyEvent event) {
            if (event.getAction() == KeyEvent.ACTION_DOWN && keyText(event)) {
                typedKey = event.getKeyCode();
                super.commitText(new String(Character.toChars(event.getUnicodeChar())), 1);
                return true;
            }
            if (event.getAction() == KeyEvent.ACTION_UP && event.getKeyCode() == typedKey) {
                typedKey = KeyEvent.KEYCODE_UNKNOWN;
                return true;
            }
            return super.sendKeyEvent(event);
        }
    }
}
