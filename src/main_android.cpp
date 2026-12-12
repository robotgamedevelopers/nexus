// nexus on Android: the window as a NativeActivity (Prax's Android backend through its Studio app), filling the
// activity. The iOS app again (main_ios.cpp), with the same view, frame host, board and link: a client of nexus-server,
// a thin portal as the desktop window is (AGENTS.md). What an Android app cannot run is left out of this build
// (build_parts.h NEXUS_PROCESSES): no terminal tabs and no attachment upload.
//
// The activity's native_app_glue calls android_main on a thread of its own, which hands the activity to Prax
// (pr/app_android.h) and runs on it what main_ios.cpp's main runs: the arguments, read from the launch intent's extras
// (android_launch.h), then the window. It reaches nexus-server as the iOS app does, over mosh's transport after
// `nexus-server new` over the ssh inside the app (link/inapp_ssh.h): the server is the `server` extra, the client
// config's `server user@host` (client_home.h), or the one the person gives the window, which asks at first launch and
// keeps it (server_choice.h).
//
// Where it keeps its files (android_launch.h appDirs): the client home is HOME/.nexus/client with HOME the app's files
// directory, set in this process before anything reads it (client_home.h resolves the home in one place, from HOME);
// the device's ssh key (0600 SEC1 PEM, as iOS makes it) and known_hosts are in no_backup, the directory beside it that
// no backup copies, and the manifest turns backups off besides (docs/android.md).
//
// Launched with the `state` extra, the window shows a server's state file as the desktop's `--screenshot --state` draws
// it (state_window.h), live; `lost` with it shows it as once the server is lost.
//
// What goes to stderr and stdout here goes to the system's log, tag `nexus` (`adb logcat -s nexus`): an app's standard
// streams go nowhere on Android.
//
// The client lock (client_lock.h) is a later layer. Its seam is where main_ios.cpp calls into IosLock: open() starts
// the lock, closeWindow() stops it, appEvent() feeds it the lifecycle, beginFrame() its answers and time, and event()
// lets input through only while it is unlocked. Here none of these is called, View::lockScreen stays empty and every
// input reaches the frame host.

#include <android/log.h>
#include <android/native_activity.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "clip_write.h"
#include "pr/app_android.h"
#include "pr/app_device.h"
#include "pr/app_select.h"
#include "pr/compress_select.h"
#include "pr/draw_select.h"
#include "pr/font_set.h"
#include "pr/gpu_select.h"
#include "pr/image_select.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "picture_pool.h"
#include "studio_startup.h"
#include "pr/studio_app.h"
#include "pr/studio_window.h"
#include "pr/text_font.h"
#include "pr/time.h"
#include "pr/ui.h"

#include "android_ime.h"
#include "android_launch.h"
#include "board.h"
#include "client_home.h"
#include "client_home_keep.h"
#include "frame_host.h"
#include "frame_trace.h"
#include "hitch.h"
#include "idiom.h"
#include "keyboard_room.h"
#include "link/bootstrap.h"
#include "link/client_port.h"
#include "link/inapp_ssh.h"
#include "model.h"
#include "platform.h"
#include "server_choice.h"
#include "soft_keyboard.h"
#include "state_window.h"
#include "style.h"
#include "tab_order.h"
#include "touch_pan.h"
#include "ui_sounds.h"
#include "url_opener.h"
#include "view.h"
#include "window_app.h"

#if NEXUS_PROCESSES || !defined(__ANDROID__)
#error "src/main_android.cpp is the Android app's: build it for Android only (cmake/android.cmake)"
#endif

namespace {

using namespace nexus;

// The system log's tag for nexus's own lines (Prax's are `prax`).
constexpr const char* kLogTag = "nexus";

// What the activity's Java reports (NexusActivity.java), on its UI thread, before the window opens as well as while it
// is open: the window's insets, in the window's pixels, and whether a hardware keyboard is attached. Kept here, and
// handed to the window's application (prAppAndroidSetInsets, prAppAndroidSetHardwareKeyboard) as they come while it is
// open, and at once when it opens, so the first ones are never lost. The input method's edits go to it the same way
// (android_ime.h), and its text input comes back to the activity (textInput).
struct SystemUi {
    std::mutex lock;
    PrApp* app = nullptr;           // the open window's application, while it is open
    bool haveInsets = false;
    int32_t insets[5]{};            // left, top, right and bottom of the system's bars and the cutout; the ime's bottom
    bool haveKeyboard = false;
    bool hardwareKeyboard = false;
    android::ImeSession ime;        // the input method's editing session
    JavaVM* vm = nullptr;           // for the window's thread to reach NexusActivity.textInput
    jclass activityClass = nullptr; // a global reference to NexusActivity
    jmethodID textInput = nullptr;  // NexusActivity.textInput(boolean, boolean)
    jmethodID promptTapped = nullptr; // NexusActivity.promptTapped()
    jmethodID openUrl = nullptr;    // NexusActivity.openUrl(String)
};

SystemUi& systemUi() {
    static SystemUi ui;
    return ui;
}

void handInsets(const SystemUi& ui) {
    if (ui.app != nullptr && ui.haveInsets)
        prAppAndroidSetInsets(ui.app, ui.insets[0], ui.insets[1], ui.insets[2], ui.insets[3], ui.insets[4]);
}

void handKeyboard(const SystemUi& ui) {
    if (ui.app != nullptr && ui.haveKeyboard) prAppAndroidSetHardwareKeyboard(ui.app, ui.hardwareKeyboard);
}

// NexusActivity.nativeHardwareKeyboard: the configuration says whether a hardware keyboard is attached.
void JNICALL nativeHardwareKeyboard(JNIEnv*, jclass, jboolean attached) {
    SystemUi& ui = systemUi();
    std::lock_guard<std::mutex> hold(ui.lock);
    ui.hardwareKeyboard = attached == JNI_TRUE;
    ui.haveKeyboard = true;
    handKeyboard(ui);
}

// NexusActivity.nativeImeStart: a new input connection, a new editing session.
void JNICALL nativeImeStart(JNIEnv*, jclass) {
    SystemUi& ui = systemUi();
    std::lock_guard<std::mutex> hold(ui.lock);
    ui.ime = {};
}

std::string utf8Of(JNIEnv* env, jstring s) {
    if (s == nullptr) return {};
    const jsize length = env->GetStringLength(s);
    if (length <= 0) return {};
    const jchar* chars = env->GetStringChars(s, nullptr);
    if (chars == nullptr) return {};
    std::string out = android::utf8FromUtf16(chars, std::size_t(length));
    env->ReleaseStringChars(s, chars);
    return out;
}

// The text and composition of `actions` to the window; the keys back, as Android's key codes, for the activity to send.
jintArray deliverIme(JNIEnv* env, const SystemUi& ui, const std::vector<android::ImeAction>& actions) {
    std::vector<jint> keys;
    for (const android::ImeAction& a : actions) {
        if (a.kind == android::ImeAction::Kind::Key) {
            keys.push_back(a.keycode);
            continue;
        }
        if (ui.app == nullptr) continue;
        const PrAppEventKind kind = a.kind == android::ImeAction::Kind::Text ? PrAppEventKind_Text
            : a.kind == android::ImeAction::Kind::CompositionUpdate ? PrAppEventKind_CompositionUpdate
                                                                     : PrAppEventKind_CompositionEnd;
        prAppAndroidTextInput(ui.app, kind, {a.text.data(), a.text.size()}, PrAppTextRange{a.caret, a.caret});
    }
    jintArray out = env->NewIntArray(jsize(keys.size()));
    if (out != nullptr && !keys.empty()) env->SetIntArrayRegion(out, 0, jsize(keys.size()), keys.data());
    return out;
}

// NexusActivity.nativeImeEdit: one of the input connection's edits (NexusActivity's EDIT_*), through the session.
jintArray JNICALL nativeImeEdit(JNIEnv* env, jclass, jint edit, jstring text, jint before, jint after) {
    SystemUi& ui = systemUi();
    const std::string t = utf8Of(env, text);
    std::lock_guard<std::mutex> hold(ui.lock);
    std::vector<android::ImeAction> actions;
    switch (edit) {
        case 0: actions = ui.ime.commit(t); break;
        case 1: actions = ui.ime.compose(t); break;
        case 2: actions = ui.ime.finishComposing(); break;
        case 3: actions = ui.ime.deleteAround(before, after); break;
        case 4: actions = ui.ime.editorAction(); break;
        default: break;
    }
    return deliverIme(env, ui, actions);
}

// NexusActivity.nativeKeyText: what a key typed (android_ime.h keyText), as text for the window. True if it typed.
jboolean JNICALL nativeKeyText(JNIEnv*, jclass, jint unicode, jboolean control, jboolean alt, jboolean meta) {
    const std::string text = android::keyText(uint32_t(unicode), control == JNI_TRUE, alt == JNI_TRUE, meta == JNI_TRUE);
    if (text.empty()) return JNI_FALSE;
    SystemUi& ui = systemUi();
    std::lock_guard<std::mutex> hold(ui.lock);
    if (ui.app != nullptr) prAppAndroidTextInput(ui.app, PrAppEventKind_Text, {text.data(), text.size()}, {});
    return JNI_TRUE;
}

// The window's text input changed (pr/app_android.h PrAppAndroidTextInputFn), on its thread: the activity puts the soft
// keyboard up or down (NexusActivity.textInput), on its own thread.
void textInputChanged(void*, bool editing, PrAppTextInputKind kind, PrRect) {
    SystemUi& ui = systemUi();
    if (ui.vm == nullptr || ui.activityClass == nullptr || ui.textInput == nullptr) return;
    JNIEnv* env = nullptr;
    if (ui.vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED &&
            ui.vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
        std::fprintf(stderr, "nexus: the window's thread could not reach Java: the soft keyboard stays as it is\n");
        return;
    }
    const jboolean password = kind == PrAppTextInputKind_Password ? JNI_TRUE : JNI_FALSE;
    env->CallStaticVoidMethod(ui.activityClass, ui.textInput, editing ? JNI_TRUE : JNI_FALSE, password);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

// NexusActivity.nativeSoftKeyboardMove: whether the soft keyboard comes up, goes down or stays as it is
// (soft_keyboard.h), for a cause numbered as SoftKeyboardCause; the move numbered as SoftKeyboardMove.
jint JNICALL nativeSoftKeyboardMove(JNIEnv*, jclass, jint cause, jboolean hardwareKeyboard) {
    if (cause < 0 || cause > jint(SoftKeyboardCause::WindowResumed)) return jint(SoftKeyboardMove::Keep);
    return jint(softKeyboardMove(SoftKeyboardCause(cause), hardwareKeyboard == JNI_TRUE));
}

// The person tapped the prompt (soft_keyboard.h PromptTap), on the window's thread: the activity decides whether the
// soft keyboard comes up (NexusActivity.promptTapped, which runs on its own thread).
void promptTapped() {
    SystemUi& ui = systemUi();
    if (ui.vm == nullptr || ui.activityClass == nullptr || ui.promptTapped == nullptr) return;
    JNIEnv* env = nullptr;
    if (ui.vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED &&
            ui.vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
        std::fprintf(stderr, "nexus: the window's thread could not reach Java: the soft keyboard stays down\n");
        return;
    }
    env->CallStaticVoidMethod(ui.activityClass, ui.promptTapped);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

// A link for the device's browser (url_opener.h handedBrowser), on the link opener's thread: NexusActivity.openUrl. The
// thread is attached to Java for its life and detached as it ends (ART aborts on a thread that ends attached). True
// when the system took the link.
bool openUrl(const std::string& url) {
    JavaVM* vm = nullptr;
    jclass activityClass = nullptr;
    jmethodID method = nullptr;
    {
        SystemUi& ui = systemUi();
        std::lock_guard<std::mutex> hold(ui.lock);
        vm = ui.vm;
        activityClass = ui.activityClass;
        method = ui.openUrl;
    }
    if (vm == nullptr || activityClass == nullptr || method == nullptr) return false;
    struct Attached {
        JavaVM* vm = nullptr;
        ~Attached() {
            if (vm != nullptr) vm->DetachCurrentThread();
        }
    };
    thread_local Attached attached;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        attached.vm = vm;
    }
    if (env->PushLocalFrame(4) != JNI_OK) {
        env->ExceptionClear();
        return false;
    }
    const std::vector<uint16_t> utf16 = android::utf16FromUtf8(url);
    jstring link = env->NewString(utf16.data(), jsize(utf16.size()));
    const jboolean took = link != nullptr ? env->CallStaticBooleanMethod(activityClass, method, link) : JNI_FALSE;
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->PopLocalFrame(nullptr);
    return took == JNI_TRUE;
}

// NexusActivity.nativeInsets: the decor view's insets changed.
void JNICALL nativeInsets(JNIEnv*, jclass, jint left, jint top, jint right, jint bottom, jint ime) {
    SystemUi& ui = systemUi();
    std::lock_guard<std::mutex> hold(ui.lock);
    ui.insets[0] = left;
    ui.insets[1] = top;
    ui.insets[2] = right;
    ui.insets[3] = bottom;
    ui.insets[4] = ime;
    ui.haveInsets = true;
    handInsets(ui);
}

// The window opened over `app`, or closed (null): what the activity reports goes to it from now on, and its text input
// comes back.
void systemUiWindow(PrApp* app) {
    SystemUi& ui = systemUi();
    std::lock_guard<std::mutex> hold(ui.lock);
    if (ui.app != nullptr && app == nullptr) prAppAndroidSetTextInputFn(ui.app, nullptr, nullptr);
    ui.app = app;
    if (app != nullptr) prAppAndroidSetTextInputFn(app, textInputChanged, nullptr);
    handInsets(ui);
    handKeyboard(ui);
}

// stdout and stderr, which go nowhere in an app, to the system's log: each line read off a pipe on a thread of its own.
// Once per process (the activity may be made again in the same process, and android_main run again).
void logStandardStreams() {
    static std::once_flag once;
    std::call_once(once, [] {
        int fds[2];
        if (pipe(fds) != 0) {
            __android_log_print(ANDROID_LOG_ERROR, kLogTag, "no pipe for stderr (%s): nexus's lines are lost",
                std::strerror(errno));
            return;
        }
        std::setvbuf(stdout, nullptr, _IOLBF, 0);
        std::setvbuf(stderr, nullptr, _IONBF, 0);
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[1]);
        std::thread([fd = fds[0]] {
            std::string line;
            char buffer[512];
            for (;;) {
                const ssize_t n = read(fd, buffer, sizeof buffer);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                for (ssize_t i = 0; i < n; ++i) {
                    if (buffer[i] != '\n') {
                        line += buffer[i];
                        continue;
                    }
                    __android_log_write(ANDROID_LOG_INFO, kLogTag, line.c_str());
                    line.clear();
                }
            }
        }).detach();
    });
}

// The launch intent's extras (android_launch.h Extra), through JNI on this thread: Activity.getIntent().getExtras(),
// each key of its keySet() with String.valueOf of its value. None when the intent has no extras. False, with why, when
// a call throws.
bool intentExtras(ANativeActivity* activity, std::vector<android::Extra>* out, std::string* why) {
    JavaVM* vm = activity->vm;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
            *why = "this thread could not attach to Java to read the launch's extras";
            return false;
        }
        attached = true;
    }
    bool ok = env->PushLocalFrame(32) == JNI_OK;
    const auto threw = [&](const char* what) {
        if (!env->ExceptionCheck()) return false;
        env->ExceptionClear();
        *why = std::string("reading the launch's extras: ") + what + " threw";
        return true;
    };
    if (ok) {
        jclass activityClass = env->GetObjectClass(activity->clazz);
        // Only honor Intent launch extras (server-command, server, ssh-port, state, lost) in debuggable builds.
        jmethodID getAppInfo = env->GetMethodID(activityClass, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
        jobject appInfo = getAppInfo != nullptr ? env->CallObjectMethod(activity->clazz, getAppInfo) : nullptr;
        ok = !threw("Context.getApplicationInfo") && getAppInfo != nullptr;
        bool debuggable = false;
        if (ok && appInfo != nullptr) {
            jclass appInfoClass = env->GetObjectClass(appInfo);
            jfieldID flagsField = env->GetFieldID(appInfoClass, "flags", "I");
            jfieldID flagDebuggableField = env->GetStaticFieldID(appInfoClass, "FLAG_DEBUGGABLE", "I");
            ok = !threw("ApplicationInfo.flags") && flagsField != nullptr && flagDebuggableField != nullptr;
            if (ok) {
                const jint flags = env->GetIntField(appInfo, flagsField);
                const jint flagDebuggable = env->GetStaticIntField(appInfoClass, flagDebuggableField);
                debuggable = (flags & flagDebuggable) != 0;
            }
        }
        if (ok && debuggable) {
            jmethodID getIntent = env->GetMethodID(activityClass, "getIntent", "()Landroid/content/Intent;");
            jobject intent = getIntent != nullptr ? env->CallObjectMethod(activity->clazz, getIntent) : nullptr;
            ok = !threw("Activity.getIntent") && getIntent != nullptr;
            jobject bundle = nullptr;
            if (ok && intent != nullptr) {
                jclass intentClass = env->GetObjectClass(intent);
                jmethodID getExtras = env->GetMethodID(intentClass, "getExtras", "()Landroid/os/Bundle;");
                bundle = getExtras != nullptr ? env->CallObjectMethod(intent, getExtras) : nullptr;
                ok = !threw("Intent.getExtras") && getExtras != nullptr;
            }
            if (ok && bundle != nullptr) {
                jclass bundleClass = env->GetObjectClass(bundle);
                jclass setClass = env->FindClass("java/util/Set");
                jclass stringClass = env->FindClass("java/lang/String");
                jmethodID keySet = env->GetMethodID(bundleClass, "keySet", "()Ljava/util/Set;");
                jmethodID get = env->GetMethodID(bundleClass, "get", "(Ljava/lang/String;)Ljava/lang/Object;");
                jmethodID toArray = env->GetMethodID(setClass, "toArray", "()[Ljava/lang/Object;");
                jmethodID valueOf = env->GetStaticMethodID(stringClass, "valueOf", "(Ljava/lang/Object;)Ljava/lang/String;");
                ok = !threw("looking up Bundle's methods") && keySet && get && toArray && valueOf;
                jobjectArray keys = nullptr;
                if (ok) {
                    jobject set = env->CallObjectMethod(bundle, keySet);
                    keys = set != nullptr ? static_cast<jobjectArray>(env->CallObjectMethod(set, toArray)) : nullptr;
                    ok = !threw("Bundle.keySet");
                }
                const jsize count = ok && keys != nullptr ? env->GetArrayLength(keys) : 0;
                for (jsize i = 0; ok && i < count; ++i) {
                    auto key = static_cast<jstring>(env->GetObjectArrayElement(keys, i));
                    jobject value = env->CallObjectMethod(bundle, get, key);
                    auto shown = static_cast<jstring>(env->CallStaticObjectMethod(stringClass, valueOf, value));
                    ok = !threw("Bundle.get");
                    if (ok) out->push_back({utf8Of(env, key), utf8Of(env, shown)});
                    env->DeleteLocalRef(key);
                    env->DeleteLocalRef(value);
                    env->DeleteLocalRef(shown);
                }
            }
        }
        env->PopLocalFrame(nullptr);
    } else {
        *why = "no room for Java's local references to read the launch's extras";
    }
    if (attached) vm->DetachCurrentThread();
    return ok;
}

// A directory of the app's own, made 0700 if missing and set to 0700.
bool ownDirectory(const std::string& dir, std::string* why) {
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        *why = "cannot make " + dir + ": " + std::strerror(errno);
        return false;
    }
    if (chmod(dir.c_str(), 0700) != 0) {
        *why = "cannot set " + dir + " to mode 0700: " + std::strerror(errno);
        return false;
    }
    return true;
}

struct App {
    GpuStartup gpuStartup;
    Model* model = nullptr;
    View view;
    UiSounds sounds;    // the window's sounds, the path every client shares (ui_sounds.h)
    FrameTrace frameTrace;
    Look look;
    PrFontSet* fonts = nullptr;
    PrStudioWindow* window = nullptr;
    std::unique_ptr<UrlOpener> urls;
    FrameHost host;
    std::atomic<PrApp*> wakeApp{nullptr};   // while the window is open: for the link's thread to wake it
    std::unique_ptr<link::ClientPort> link;
    bool linked = false;                    // the window reaches a server (not a state file): it has the sprint tab
    std::string home;                       // the client home, for the board's storage
    std::unique_ptr<PraxBoard> board;       // the sprint tab's page, while the window is open
    PrAppInsets safeArea{};                 // the frame's safe area (the system's bars and the cutout, as the activity
                                            // reports them: NexusActivity.java)
    PrRect keyboard{};                      // the frame's on-screen keyboard, as last said in the log
    float keyboardRoom = 0;                 // px of content above the on-screen keyboard this frame; 0: none covers it
    bool framed = false;                    // a frame has begun: the first is said in the log
    TouchPan pan;
    PromptTap promptTap;                    // a tap on the prompt brings the soft keyboard (soft_keyboard.h)
    std::vector<PrAppEvent> panned;         // the events the pan gives in place of one
    HitchDetector hitch{HitchClock{[](void*) { return prTimeMonotonicMilliseconds(); }, nullptr},
        HitchLog{[](void*, const char* line) { std::fprintf(stderr, "%s\n", line); }, nullptr}};
    // What the window keeps in its client home (client_home_keep.h), the server's part once the server is known.
    ClientHome homeKept;
};

// The server the window asks for when nothing names one (server_choice.h), kept in its home's server.txt: as on iOS
// (main_ios.cpp AskedServer), the first one kept starts the link, and a change made while linked is kept for the next
// launch.
struct AskedServer : ServerChoice {
    TabOrderStore store;
    std::string kept;
    std::string field;
    std::string why;
    bool open = false;
    bool linked = false;
    std::function<void(const std::string&)> start;

    bool asking() override { return open; }
    std::string_view current() override { return kept; }
    std::string_view typed() override { return field; }
    std::string_view problem() override { return why; }
    void type(std::string_view text) override {
        field = std::string(text);
        why.clear();
    }
    void submit() override {
        std::string address;
        std::string reason;
        if (!parseServerAddress(field, true, &address, &reason)) {
            why = reason;
            return;
        }
        if (address != kept && !store.write(formatServerFile(address), &reason)) {
            why = reason;
            return;
        }
        const bool changed = address != kept;
        kept = address;
        field = address;
        if (linked && changed) {
            why = "Kept. nexus connects to " + address + " the next time it opens.";
            return;
        }
        why.clear();
        open = false;
        if (!linked && start) {
            linked = true;
            start(address);
        }
    }
    void change() override {
        field = kept;
        why.clear();
        open = true;
    }
    void cancel() override {
        if (!kept.empty()) open = false;
    }
};

App& appOf(void* context) {
    return *static_cast<App*>(context);
}

// The app's own events (PrStudioAppDesc::event): the local clock's timer, and the app's lifecycle: leaving the
// foreground, every AI tab's held message and draft is saved and every waiting write made, as the system may end the
// app without another frame (as iOS's, main_ios.cpp).
void appEvent(void* context, PrStudioApp* app, const PrAppEvent* e) {
    App& a = appOf(context);
    if (e->kind == PrAppEventKind_Timer && e->tag == 5) {
        if (updateLocalCalendar(a.view.calendar) && a.window) prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
    }
    if (e->kind == PrAppEventKind_LifecycleChanged && prAppLifecycle(prStudioAppApp(app)) != PrAppLifecycle_Active)
        a.homeKept.keepNow(a.host);
}

bool open(void* context, PrStudioWindow* window) {
    App& a = appOf(context);
    updateLocalCalendar(a.view.calendar);
    prAppTimerSet(prStudioWindowApp(window), 5, 1, 1);
    a.window = window;
    a.wakeApp = prStudioWindowApp(window);
    systemUiWindow(prStudioWindowApp(window));
    PrKitTheme theme = windowTheme(a.fonts, false);
    prKitSetTheme(prStudioWindowKit(window), &theme);
    a.urls = std::make_unique<UrlOpener>(handedBrowser(openUrl));
    a.view.openLink = a.urls->handle();
    a.host.signIn.openUrl = a.urls->handle();
    a.host.signIn.shown();
    a.host.ui = prStudioWindowUi(window);
    a.view.copy = [&a](const std::string& text) {
        return a.window && prAppDataWriteText(prStudioWindowApp(a.window), kPrAppDataSourceClipboard,
            {text.data(), text.size()}) == PrStatus_Ok;
    };
    // A copy of a reply's image, or of a selection across one, in every flavour the platform takes (clip_write.h).
    a.view.copyClip = [&a](const ClipContent& clip) { return a.window && writeClip(prStudioWindowApp(a.window), clip); };
    // The sprint tab's page, the board at the address the server sends (board.h offer): this build looks none up.
    if (a.linked) {
        PraxBoard::Desc board;
        board.kit = prStudioWindowKit(window);
        board.fonts = a.fonts;
        board.app = prStudioWindowApp(window);
        board.window = prStudioWindowAppWindow(window);
        if (!a.home.empty()) board.storageDirectory = a.home + "/dashboard-storage";
        board.initialExtent = {1000, 780};
        board.open = a.urls->handle();
        a.board = std::make_unique<PraxBoard>(board);
        a.board->setTouchPans(true);
        a.view.board = a.board.get();
        a.host.board = a.board.get();
    }
    PrAppDisplayInfo info{};
    a.hitch.setRefreshRate(prAppDisplays(prStudioWindowApp(window), &info, 1) != 0 ? double(info.refreshRate) : 0);
    std::fprintf(stderr, "nexus: the window opened (display %.0fx%.0f at %.0f Hz, ratio %.2f, headroom %.2f)\n",
        double(info.extent.x), double(info.extent.y), double(info.refreshRate), double(info.display.pixelRatio),
        double(info.display.headroom));
    return true;
}

void closeWindow(void* context, PrStudioWindow*, PrStatus) {
    stopClipWrites();     // no copy's pixels reach the window once it goes (clip_write.h)
    App& a = appOf(context);
    a.view.pictureLoads.finish();   // no source-open callback may wake the app after shutdown
    a.homeKept.keepNow(a.host);
    systemUiWindow(nullptr);
    a.frameTrace.flush();
    a.window = nullptr;
    a.wakeApp = nullptr;
    a.view.openLink = nullptr;
    a.view.copy = nullptr;
    a.host.signIn.openUrl = nullptr;
    a.host.ui = nullptr;
    a.host.board = nullptr;
    a.view.board = nullptr;
    a.board.reset();
    a.urls.reset();
}

// When the window stops drawing (no device, no swap chain), with why, and when it draws again: said in the log, as
// nothing else would say it.
void drawStatus(void* context, PrStudioWindow* window, PrStatus status) {
    if (stopOnGpuStartupError(appOf(context).gpuStartup, window, status)) return;
    if (status == PrStatus_Ok)
        std::fprintf(stderr, "nexus: the window draws\n");
    else
        std::fprintf(stderr, "nexus: the window cannot draw (status %d); it tries again at each frame\n", int(status));
}

// The kit's own palette, so that Studio keeps the window's theme (main.cpp palette says why).
void palette(void*, PrStudioWindow* window, const PrAppUserPreferences*, PrKitPalette* out) {
    *out = prStudioWindowKit(window)->theme.palette;
}

void take(App& a, PrStudioWindow* window, const PrAppEvent& e);

void beginFrame(void* context, PrStudioWindow* window, const PrAppFrame* f) {
    App& a = appOf(context);
    a.gpuStartup.ready = true;
    if (!a.framed) {
        a.framed = true;
        std::fprintf(stderr, "nexus: the first frame, %.0fx%.0f, safe area %.0f %.0f %.0f %.0f (top left bottom right)\n",
            double(f->extent.x), double(f->extent.y), double(f->safeArea.top), double(f->safeArea.left),
            double(f->safeArea.bottom), double(f->safeArea.right));
    }
    updateLocalCalendar(a.view.calendar);
    a.hitch.begin();
    const auto same = [](const PrAppInsets& x, const PrAppInsets& y) {
        return x.top == y.top && x.left == y.left && x.bottom == y.bottom && x.right == y.right;
    };
    if (!same(a.safeArea, f->safeArea) || !(a.keyboard == f->keyboard))
        std::fprintf(stderr, "nexus: %.0fx%.0f, safe area %.0f %.0f %.0f %.0f (top left bottom right), keyboard %.0f to %.0f\n",
            double(f->extent.x), double(f->extent.y), double(f->safeArea.top), double(f->safeArea.left),
            double(f->safeArea.bottom), double(f->safeArea.right), double(f->keyboard.top), double(f->keyboard.bottom));
    a.safeArea = f->safeArea;
    a.keyboard = f->keyboard;
    // A hardware keyboard is the input while one is attached (DeviceFacts::hardwareKeyboard, from the frame as on iOS):
    // no room is kept for a soft one, whatever the system reports.
    a.view.device.hardwareKeyboard = f->hardwareKeyboard;
    a.keyboardRoom = roomAboveKeyboard(f->extent, f->safeArea, f->keyboard, a.view.device.hardwareKeyboard);
    // The form factor (idiom.h): a tablet's from a smaller side of 600 logical pixels, as Android draws the line, else a
    // phone's. Every phone and tablet rule follows from it in shared code, as on iPad and iPhone: a tablet's content
    // stands ui_style.tablet_edge from its sides (promptWidthFor), and on both the AI's replies and the person's messages
    // take the column's whole width (View::fullWidthMessages).
    a.view.idiom = idiomForWindow(f->extent.x, f->extent.y);
    a.view.touchScreen = true;  // the double-tap account menu under the tab, not the pointer's session menu
    a.view.fullWidthMessages = a.view.windowApp.surface.flags.mobile_full_width_replies;
    a.view.dialogsAtTop = a.view.windowApp.surface.flags.mobile_top_dialogs;
    a.view.tapEndsEditing = a.view.windowApp.surface.flags.mobile_tap_ends_editing;
    a.host.beginFrame(prStudioWindowKit(window), a.fonts, f->time, f->display);
    // A finger's coast moves on with the frame (touch_pan.h).
    a.panned.clear();
    a.pan.frame(f->time, a.panned);
    for (const PrAppEvent& e : a.panned) take(a, window, e);
}

// The events the window takes, for a tap on the prompt's box (soft_keyboard.h PromptTap), which alone brings the soft
// keyboard; a press is in the box by the same test as FrameHost::watchTap's.
void watchPromptTap(App& a, PrStudioWindow* window, const PrAppEvent& e) {
    bool inPrompt = false;
    if (e.kind == PrAppEventKind_PointerDown) {
        PrLayoutTree* tree = prUiTree(prStudioWindowUi(window));
        const PrVec2 p = e.pointer.position;
        const auto hit = [&](PrLayoutNode box) {
            if (box == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, box)) return false;
            const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, box, PrLayoutCoordinates_Viewport));
            return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
        };
        inPrompt = hit(a.view.promptBox);
        if (!inPrompt) {
            for (const PrLayoutNode field : a.view.textFields) {
                if (hit(field)) {
                    inPrompt = true;
                    break;
                }
            }
        }
    }
    if (a.promptTap.event(e, inPrompt)) promptTapped();
}

// An event for the window, as Prax's Studio window gives it: to nexus, and what nexus does not take to the window's ui.
void take(App& a, PrStudioWindow* window, const PrAppEvent& e) {
    watchPromptTap(a, window, e);
    if (e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_Text || e.kind == PrAppEventKind_PointerDown)
        a.view.lastInput = e.time;
    if (!a.host.event(e)) prUiPushEvent(prStudioWindowUi(window), kPrUiViewportMain, &e);
}

// A finger's drag pans, as Prax's UIKit backend makes it on iOS (touch_pan.h): its pointer events go through the pan,
// which gives the window Scroll events in their place once the drag passes the slop (View::touchPans says where a
// finger pans). Everything else reaches nexus as it came.
bool event(void* context, PrStudioWindow* window, const PrAppEvent* e) {
    auto& a = appOf(context);
    a.panned.clear();
    a.pan.event(*e, a.view.touchPans(), a.panned);
    if (a.panned.size() == 1 && a.panned[0].kind == e->kind) {
        if (e->kind == PrAppEventKind_KeyDown || e->kind == PrAppEventKind_Text || e->kind == PrAppEventKind_PointerDown)
            a.view.lastInput = e->time;
        watchPromptTap(a, window, *e);
        return a.host.event(*e);
    }
    const std::vector<PrAppEvent> given = a.panned;
    for (const PrAppEvent& p : given) take(a, window, p);
    if (a.pan.coasting()) prAppWindowRequestFrame(prStudioWindowAppWindow(window));
    return true;
}

// The window in the part of the viewport the system's bars and the on-screen keyboard leave (keyboard_room.h), as on
// iOS (main_ios.cpp build).
void build(void* context, PrStudioWindow* window, PrLayoutNode root, PrVec2 extent) {
    App& a = appOf(context);
    a.view.menuShown = false;   // the phone's list says again whether it shows (View::touchPans)
    a.host.buildAbove(prStudioWindowKit(window), root, contentBox(extent, a.safeArea, a.keyboardRoom));
}

bool laidOut(void* context, PrStudioWindow*) {
    App& a = appOf(context);
    return windowWantsFrame(a.view) || a.pan.coasting();
}

void trace(void* context, const PrStudioWindowFrameTimes* t) {
    App& a = appOf(context);
    if (a.view.windowApp.surface.flags.performance_recording)
        a.frameTrace.record(prTimeSystemToUnixMilliseconds(prTimeSystemNow()), prTimeMonotonicMilliseconds(),
            {t->total, t->wait, t->build, t->scene, t->play, t->render, t->gap, t->inputWait, t->extent.x, t->extent.y});
    HitchDetector& hitch = a.hitch;
    if (hitch.inFrame()) {
        hitch.add(Phase::Layout, t->build);
        hitch.add(Phase::Draw, t->scene + t->play);
        hitch.add(Phase::Present, t->render);
        hitch.end();
    }
}

// The client home's files: the applied client policy, the frame trace, and what every window keeps
// (client_home_keep.h: the AIs' saved order, the tab layout, the selected tab, the text scale, hide mode, and once the
// server is known its kept drafts and held messages), as iOS's (main_ios.cpp keepHome).
void keepHome(App& a, const std::string& home) {
    static StoreWriter writer;
    if (home.empty()) return;
    const auto traceStore = writer.wrap(frameTraceStore(home + "/performance.jsonl"));
    a.frameTrace.write = [traceStore](const std::string& batch) { std::string why; traceStore.write(batch, &why); };
    a.view.application->watch(home + "/policy.bundle.json");
    a.homeKept.openStores(writer, home);
    ClientHomeRead what;
    what.serverLater = true;
    for (const std::string& line : a.homeKept.read(what)) std::fprintf(stderr, "nexus: %s\n", line.c_str());
    a.homeKept.keep(a.host, true);
}

// What main_ios.cpp's main runs, from the arguments on: 0 once the window has run, else what stopped it before.
int run(const android::LaunchArgs& args, const android::AppDirs& dirs) {
    // --server-command, else the client config's server-command: the words the link runs in place of nexus-server new.
    std::vector<std::string> serverWords;
    {
        const std::string command = !args.serverCommand.empty() ? args.serverCommand : clientConfig().serverCommand;
        std::string why;
        if (!command.empty() && !link::serverCommandWords(command, &serverWords, &why)) {
            std::fprintf(stderr, "nexus: --server-command: %s\n", why.c_str());
            return 2;
        }
    }
    Model model({});   // no dashboards and no AIs yet: both are the server's, as on the desktop
    App a;
    a.model = &model;
    a.view.model = &model;
    a.view.dialogsAtTop = true;
    a.view.tapEndsEditing = true;
    a.view.look = &a.look;
    a.host.model = &model;
    a.host.view = &a.view;
    a.host.hitch = &a.hitch;
    // Every `sounds` cue through the voice, as on the desktop and iOS (ui_sounds.h): an AAudio stream of the system's
    // own sounds, so the system's volume for them and its silent modes apply (ui_audio_aaudio.h).
    a.sounds.attach(a.view, [&a] { return a.host.soundScope(); });
    if (!args.state.empty()) {
        sync::Sessions held;
        std::string why;
        if (!readStateAt(args.state, &held, &why) || !showHeldState(held, args.lost, 0, model, a.view, a.host, &why)) {
            std::fprintf(stderr, "nexus: %s\n", why.c_str());
            return 2;
        }
    }
    // The link, unless the window shows a state file: to --server, the client config's server, or the server the
    // person gave the window (server_choice.h), which it asks for when none is kept.
    AskedServer asked;
    if (args.state.empty()) {
        std::string home;
        std::string why;
        if (!clientHome(&home, &why) || !makeClientHome(home, &why))
            std::fprintf(stderr, "nexus: %s\n", why.c_str());
        if (!ownDirectory(dirs.noBackup, &why)) std::fprintf(stderr, "nexus: %s\n", why.c_str());
        const int sshPort = args.sshPort;
        auto startLink = [&a, dirs, serverWords, sshPort, home](const std::string& serverHost) {
            if (!home.empty()) a.sounds.keep(home, serverHost);     // each conversation's /quiet, kept for this server
            // The drafts and held messages kept for this server, each change then saved for it (client_home_keep.h).
            for (const std::string& line : a.homeKept.keepServer(a.host, serverHost))
                std::fprintf(stderr, "nexus: %s\n", line.c_str());
            link::InAppSshOptions ssh;
            ssh.dir = dirs.noBackup;
            ssh.port = sshPort;
            ssh.publicCopy = dirs.publicCopy;
            ssh.comment = "nexus-android";
            link::ClientLink::Options options;
            options.bootstrap.host = serverHost;
            if (!serverWords.empty()) options.bootstrap.command = serverWords;
            options.run = link::inAppSsh(ssh);
            options.wake = [&a] {
                if (PrApp* app = a.wakeApp.load())
                    prAppWake(app);
            };
            a.link = std::make_unique<link::ClientPort>(std::move(options));
            a.host.connect(a.link.get(), serverHost);
        };
        a.linked = true;
        a.home = home;
        keepHome(a, home);
        // A server named at launch is kept, when none is, for the next launch from the launcher (as on iOS).
        if (!args.server.empty()) {
            std::string warning;
            keepGivenServer(fileServerStore(home), args.server, true, &warning);
            if (!warning.empty()) std::fprintf(stderr, "nexus: %s\n", warning.c_str());
        }
        if (!args.server.empty() || clientConfig().serverSet) {
            startLink(!args.server.empty() ? args.server : clientConfig().serverHost);
        } else {
            asked.store = fileServerStore(home);
            asked.kept = loadServerAddress(asked.store, true, &why);
            if (!why.empty()) std::fprintf(stderr, "nexus: %s\n", why.c_str());
            asked.start = startLink;
            a.view.serverChoice = &asked;
            if (asked.kept.empty()) {
                asked.open = true;
            } else {
                asked.linked = true;
                startLink(asked.kept);
            }
        }
    }

    a.fonts = prFontSetCreate(nullptr);
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    if (system == nullptr) std::fprintf(stderr, "nexus: the system's fonts could not be read (Prax's font system)\n");
    prFontSetSetSystem(a.fonts, system);
    prFontSetSetDefaultFamily(a.fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));

    PrStudioWindowDesc window{
        .title = "nexus",
        .extent = {1000, 780},
        .role = PrAppWindowRole(PrAppWindowRole_Normal),
        .backdrop = PrAppWindowBackdrop(PrAppWindowBackdrop_Opaque),
        .intent = PrGpuSwapChainIntent_Hdr,
        .open = open,
        .palette = palette,
        .beginFrame = beginFrame,
        .event = event,
        .build = build,
        .laidOut = laidOut,
        .drawStatus = drawStatus,
        .close = closeWindow,
        .trace = trace,
        .context = &a,
    };
    PrAppOptions options = prAppOptionsDefault();
    options.windowModel = PrAppWindowModel_Single;
    const std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> glyphCompress(
        prCompressCodecSetCreateDefault(), prCompressCodecSetDestroy);
    const std::unique_ptr<PrImageCodecSet, decltype(&prImageCodecSetDestroy)> glyphImages(
        glyphCompress ? prImageCodecSetCreateDefault(glyphCompress.get()) : nullptr, prImageCodecSetDestroy);
    const auto pictures = nexus::makePicturePool();
    PrStudioAppDesc desc{.fonts = a.fonts, .options = &options, .pool = pictures.get(),
        .compress = glyphCompress.get(),
        .images = glyphImages.get(), .window = &window, .lastWindow = PrStudioAppLastWindow_Stop,
        .event = appEvent, .context = &a};
    const PrStatus status = nexus::runStudio(a.gpuStartup, desc, window.hidden);
    if (status != PrStatus_Ok)
        std::fprintf(stderr, "nexus: the window could not open or the run could not start (status %d)\n", int(status));
    if (a.link) a.link->close();
    prFontSetDestroy(a.fonts);
    if (system != nullptr) prFontSystemDestroy(system);
    return status == PrStatus_Ok ? 0 : 1;
}

} // namespace

// native_app_glue's entry, on the activity's own thread. The arguments come from the launch intent's extras, the
// directories from the activity; then the window runs until the activity ends. A launch that cannot start says why in
// the log and finishes the activity, rather than leave it standing empty.
extern "C" void android_main(struct android_app* activity) {
    logStandardStreams();
    ANativeActivity* native = activity->activity;
    std::vector<android::Extra> extras;
    std::vector<std::string> argv;
    android::LaunchArgs args;
    android::AppDirs dirs;
    std::string why;
    const bool ready = intentExtras(native, &extras, &why) && android::argsFromExtras(extras, &argv, &why) &&
        android::parseLaunchArgs(argv, &args, &why) &&
        android::appDirs(native->internalDataPath, native->externalDataPath, &dirs, &why);
    if (!ready) {
        std::fprintf(stderr, "nexus: %s\n", why.c_str());
        ANativeActivity_finish(native);
        return;
    }
    std::string line = "nexus: launched";
    for (const std::string& arg : argv) line += " " + arg;
    std::fprintf(stderr, "%s\n", line.c_str());
    // The client home (client_home.h) is HOME's: the app's files directory, before anything reads it.
    setenv("HOME", dirs.home.c_str(), 1);
    prAppAndroidSetActivity(activity);
    const int status = run(args, dirs);
    prAppAndroidSetActivity(nullptr);
    // The text input's calls into Java attached this thread (textInputChanged): it leaves before it ends.
    JNIEnv* env = nullptr;
    if (native->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) native->vm->DetachCurrentThread();
    if (status != 0) {
        std::fprintf(stderr, "nexus: stopped (status %d)\n", status);
        ANativeActivity_finish(native);
    }
}

// The natives of NexusActivity.java, registered when its static block loads this library (System.loadLibrary), before
// NativeActivity opens it again for the window. A library loaded by anything else finds no such class and registers none.
extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    jclass activity = env->FindClass("com/robotgamedevelopers/nexus/NexusActivity");
    if (activity == nullptr) {
        env->ExceptionClear();
        __android_log_write(ANDROID_LOG_WARN, kLogTag, "no NexusActivity class: the activity's insets are not reported");
        return JNI_VERSION_1_6;
    }
    static const JNINativeMethod methods[] = {
        {"nativeInsets", "(IIIII)V", reinterpret_cast<void*>(nativeInsets)},
        {"nativeHardwareKeyboard", "(Z)V", reinterpret_cast<void*>(nativeHardwareKeyboard)},
        {"nativeImeStart", "()V", reinterpret_cast<void*>(nativeImeStart)},
        {"nativeImeEdit", "(ILjava/lang/String;II)[I", reinterpret_cast<void*>(nativeImeEdit)},
        {"nativeKeyText", "(IZZZ)Z", reinterpret_cast<void*>(nativeKeyText)},
        {"nativeSoftKeyboardMove", "(IZ)I", reinterpret_cast<void*>(nativeSoftKeyboardMove)},
    };
    if (env->RegisterNatives(activity, methods, sizeof methods / sizeof methods[0]) != JNI_OK) {
        env->ExceptionClear();
        __android_log_write(ANDROID_LOG_ERROR, kLogTag, "NexusActivity's natives could not be registered");
        return JNI_ERR;
    }
    SystemUi& ui = systemUi();
    {
        std::lock_guard<std::mutex> hold(ui.lock);
        ui.vm = vm;
        ui.activityClass = static_cast<jclass>(env->NewGlobalRef(activity));
        ui.textInput = env->GetStaticMethodID(activity, "textInput", "(ZZ)V");
        if (ui.textInput == nullptr) {
            env->ExceptionClear();
            __android_log_write(ANDROID_LOG_ERROR, kLogTag, "NexusActivity has no textInput(boolean, boolean): no soft keyboard");
        }
        ui.promptTapped = env->GetStaticMethodID(activity, "promptTapped", "()V");
        if (ui.promptTapped == nullptr) {
            env->ExceptionClear();
            __android_log_write(ANDROID_LOG_ERROR, kLogTag, "NexusActivity has no promptTapped(): no soft keyboard");
        }
        ui.openUrl = env->GetStaticMethodID(activity, "openUrl", "(Ljava/lang/String;)Z");
        if (ui.openUrl == nullptr) {
            env->ExceptionClear();
            __android_log_write(ANDROID_LOG_ERROR, kLogTag, "NexusActivity has no openUrl(String): no link opens");
        }
    }
    env->DeleteLocalRef(activity);
    return JNI_VERSION_1_6;
}
