// Hardened JNI reader for the Android launch intent's extras (src/main_android.cpp, tests/android/jni_intent_unit.cpp).
// Checks every JNI lookup and call for pending exceptions and null handles before issuing the next JNI call, verifies
// String instances before GetStringUTFChars, always pairs GetStringUTFChars/ReleaseStringUTFChars and
// PushLocalFrame/PopLocalFrame, and detaches if this thread attached.

#pragma once

#include <jni.h>

#include <string>
#include <utility>
#include <vector>

#include "android_launch.h"

namespace nexus::android {

namespace detail {

// Android NDK's <jni.h> declares AttachCurrentThread(JNIEnv**, void*), while OpenJDK's declares
// AttachCurrentThread(void**, void*); dispatch cleanly without a type-punning cast.
template <typename VM>
inline jint attachCurrentThread(VM* vm, JNIEnv** env) {
    if constexpr (requires { vm->AttachCurrentThread(env, nullptr); }) {
        return vm->AttachCurrentThread(env, nullptr);
    } else {
        void* raw = nullptr;
        const jint rc = vm->AttachCurrentThread(&raw, nullptr);
        *env = static_cast<JNIEnv*>(raw);
        return rc;
    }
}

} // namespace detail

// Reads Activity.getIntent().getExtras() into `out`. None when the intent or its extras are null. Returns false, with
// `why`, on any JNI attachment, lookup, type, or Java exception failure (such as BadParcelableException).
inline bool readIntentExtras(JavaVM* vm, jobject activityObj, std::vector<Extra>* out, std::string* why) {
    if (why) why->clear();
    if (out) out->clear();
    if (vm == nullptr || activityObj == nullptr || out == nullptr) {
        if (why) *why = "missing Java activity to read the launch's extras";
        return false;
    }
    JNIEnv* env = nullptr;
    bool attached = false;
    const jint envStatus = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (envStatus == JNI_EDETACHED) {
        if (detail::attachCurrentThread(vm, &env) != JNI_OK || env == nullptr) {
            if (why) *why = "this thread could not attach to Java to read the launch's extras";
            return false;
        }
        attached = true;
    } else if (envStatus != JNI_OK || env == nullptr) {
        if (why) *why = "this thread could not reach Java to read the launch's extras";
        return false;
    }

    if (env->PushLocalFrame(32) != JNI_OK) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        if (why) *why = "no room for Java's local references to read the launch's extras";
        if (attached) vm->DetachCurrentThread();
        return false;
    }

    const auto threw = [&](const char* what) {
        if (!env->ExceptionCheck()) return false;
        env->ExceptionClear();
        if (why) *why = std::string("reading the launch's extras: ") + what + " threw";
        return true;
    };

    bool ok = true;
    jclass activityClass = env->GetObjectClass(activityObj);
    ok = !threw("Activity.getClass") && activityClass != nullptr;
    jmethodID getIntent = ok ? env->GetMethodID(activityClass, "getIntent", "()Landroid/content/Intent;") : nullptr;
    ok = ok && !threw("Activity.getIntent") && getIntent != nullptr;
    jobject intent = ok ? env->CallObjectMethod(activityObj, getIntent) : nullptr;
    ok = ok && !threw("Activity.getIntent");
    if (!ok && why && why->empty()) *why = "reading the launch's extras: Activity.getIntent unavailable";

    jobject bundle = nullptr;
    if (ok && intent != nullptr) {
        jclass intentClass = env->GetObjectClass(intent);
        ok = !threw("Intent.getClass") && intentClass != nullptr;
        jmethodID getExtras = ok ? env->GetMethodID(intentClass, "getExtras", "()Landroid/os/Bundle;") : nullptr;
        ok = ok && !threw("Intent.getExtras") && getExtras != nullptr;
        bundle = ok ? env->CallObjectMethod(intent, getExtras) : nullptr;
        ok = ok && !threw("Intent.getExtras");
        if (!ok && why && why->empty()) *why = "reading the launch's extras: Intent.getExtras unavailable";
    }

    if (ok && bundle != nullptr) {
        jclass bundleClass = env->GetObjectClass(bundle);
        ok = !threw("Bundle.getClass") && bundleClass != nullptr;
        jclass setClass = ok ? env->FindClass("java/util/Set") : nullptr;
        ok = ok && !threw("looking up java/util/Set") && setClass != nullptr;
        jclass stringClass = ok ? env->FindClass("java/lang/String") : nullptr;
        ok = ok && !threw("looking up java/lang/String") && stringClass != nullptr;
        jmethodID keySet = ok ? env->GetMethodID(bundleClass, "keySet", "()Ljava/util/Set;") : nullptr;
        ok = ok && !threw("looking up Bundle.keySet") && keySet != nullptr;
        jmethodID get = ok ? env->GetMethodID(bundleClass, "get", "(Ljava/lang/String;)Ljava/lang/Object;") : nullptr;
        ok = ok && !threw("looking up Bundle.get") && get != nullptr;
        jmethodID toArray = ok ? env->GetMethodID(setClass, "toArray", "()[Ljava/lang/Object;") : nullptr;
        ok = ok && !threw("looking up Set.toArray") && toArray != nullptr;
        jmethodID valueOf =
            ok ? env->GetStaticMethodID(stringClass, "valueOf", "(Ljava/lang/Object;)Ljava/lang/String;") : nullptr;
        ok = ok && !threw("looking up String.valueOf") && valueOf != nullptr;
        if (!ok && why && why->empty()) *why = "reading the launch's extras: Bundle methods unavailable";

        jobject set = ok ? env->CallObjectMethod(bundle, keySet) : nullptr;
        ok = ok && !threw("Bundle.keySet");
        jobjectArray keys =
            ok && set != nullptr ? static_cast<jobjectArray>(env->CallObjectMethod(set, toArray)) : nullptr;
        ok = ok && !threw("Set.toArray");
        const jsize count = ok && keys != nullptr ? env->GetArrayLength(keys) : 0;
        ok = ok && !threw("keys.length");

        const auto text = [&](jstring s, std::string* dst) {
            if (s == nullptr) {
                dst->clear();
                return true;
            }
            const char* chars = env->GetStringUTFChars(s, nullptr);
            if (threw("GetStringUTFChars")) {
                if (chars != nullptr) env->ReleaseStringUTFChars(s, chars);
                return false;
            }
            if (chars == nullptr) {
                if (why) *why = "reading the launch's extras: GetStringUTFChars returned null";
                return false;
            }
            *dst = chars;
            env->ReleaseStringUTFChars(s, chars);
            return true;
        };

        for (jsize i = 0; ok && i < count; ++i) {
            jobject keyObj = env->GetObjectArrayElement(keys, i);
            ok = !threw("keys[i]");
            if (ok && keyObj != nullptr && !env->IsInstanceOf(keyObj, stringClass)) {
                ok = false;
                if (why) *why = "reading the launch's extras: non-string bundle key";
            }
            ok = ok && !threw("IsInstanceOf(key)");
            jobject value = ok ? env->CallObjectMethod(bundle, get, keyObj) : nullptr;
            ok = ok && !threw("Bundle.get");
            jobject shownObj = ok ? env->CallStaticObjectMethod(stringClass, valueOf, value) : nullptr;
            ok = ok && !threw("String.valueOf");
            if (ok && shownObj != nullptr && !env->IsInstanceOf(shownObj, stringClass)) {
                ok = false;
                if (why) *why = "reading the launch's extras: String.valueOf did not return a String";
            }
            ok = ok && !threw("IsInstanceOf(value)");
            std::string k, v;
            if (ok) ok = text(static_cast<jstring>(keyObj), &k) && text(static_cast<jstring>(shownObj), &v);
            if (ok) out->push_back({std::move(k), std::move(v)});
            if (shownObj != nullptr) env->DeleteLocalRef(shownObj);
            if (value != nullptr) env->DeleteLocalRef(value);
            if (keyObj != nullptr) env->DeleteLocalRef(keyObj);
        }
    }

    if (!ok) out->clear();
    env->PopLocalFrame(nullptr);
    if (attached) vm->DetachCurrentThread();
    return ok;
}

} // namespace nexus::android
