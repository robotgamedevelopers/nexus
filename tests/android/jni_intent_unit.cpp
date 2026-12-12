// JNI boundary hardening tests for src/android_intent_jni.h, using a strict CheckJNI-style mock JavaVM/JNIEnv:
// every JNI call checks for pending Java exceptions (failing the test if a JNI call is made while an exception is
// pending), checks non-null handles, and tracks local frames, local refs, and GetStringUTFChars/ReleaseStringUTFChars.
// Runs on the build machine through qemu's user mode (cmake/android.cmake).

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "android_intent_jni.h"

namespace {

int failures = 0;

void expect(bool ok, const char* what, const std::string& detail = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "  failed: %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
}

struct FakeObj {
    enum class Kind { Activity, Intent, Bundle, KeySet, KeyArray, String, NonString, Class };
    Kind kind;
    std::string text;
};

struct FakeClass {
    std::string name;
};

struct FakeMethod {
    std::string name;
};

struct FakeJniState {
    bool pendingException = false;
    bool jniViolation = false;
    std::string violation;

    jint getEnvReturn = JNI_EDETACHED;
    jint attachReturn = JNI_OK;
    bool returnNullEnvOnGetEnv = false;
    bool returnNullEnvOnAttach = false;
    bool failPushLocalFrame = false;
    bool throwOnPushLocalFrame = false;
    bool attached = false;
    bool detached = false;

    int localFrameDepth = 0;
    std::set<jobject> liveLocalRefs;
    int activeUtfChars = 0;

    std::string throwOnFindClass;
    std::string throwOnGetMethod;
    std::string throwOnCall;
    std::string throwBundleGetOnKey;
    bool failGetStringUtfChars = false;
    bool throwGetStringUtfChars = false;
    bool nonStringKey = false;
    bool nullBundle = false;
    bool nullIntent = false;

    std::vector<std::pair<std::string, std::string>> entries{{"server", "me@studio"}, {"lost", "true"}};

    FakeClass cActivity{"Activity"}, cIntent{"Intent"}, cBundle{"Bundle"}, cSet{"java/util/Set"},
        cString{"java/lang/String"};
    FakeMethod mGetIntent{"getIntent"}, mGetExtras{"getExtras"}, mKeySet{"keySet"}, mGet{"get"}, mToArray{"toArray"},
        mValueOf{"valueOf"};

    std::vector<FakeObj*> pool;

    jobject makeObj(FakeObj::Kind k, std::string text = {}) {
        auto* o = new FakeObj{k, std::move(text)};
        pool.push_back(o);
        auto ref = reinterpret_cast<jobject>(o);
        liveLocalRefs.insert(ref);
        return ref;
    }

    ~FakeJniState() {
        for (FakeObj* o : pool) delete o;
    }

    void checkNoPending(const char* fn) {
        if (pendingException) {
            jniViolation = true;
            violation = std::string(fn) + " called with pending Java exception";
        }
    }

    void checkNonNull(const void* p, const char* fn, const char* arg) {
        if (p == nullptr) {
            jniViolation = true;
            violation = std::string(fn) + " called with null " + arg;
        }
    }
};

struct FakeVmAndEnv {
    JNINativeInterface fn{};
    JNIInvokeInterface vmFn{};
    JNIEnv env{};
    JavaVM vm{};
    FakeJniState state;

    static FakeJniState& st(JNIEnv* e) {
        return reinterpret_cast<FakeVmAndEnv*>(reinterpret_cast<char*>(e) - offsetof(FakeVmAndEnv, env))->state;
    }
    static FakeVmAndEnv& self(JavaVM* v) {
        return *reinterpret_cast<FakeVmAndEnv*>(reinterpret_cast<char*>(v) - offsetof(FakeVmAndEnv, vm));
    }

    FakeVmAndEnv() {
        fn.FindClass = [](JNIEnv* e, const char* name) -> jclass {
            auto& s = st(e);
            s.checkNoPending("FindClass");
            s.checkNonNull(name, "FindClass", "name");
            if (name && s.throwOnFindClass == name) {
                s.pendingException = true;
                return nullptr;
            }
            if (name && std::strcmp(name, "java/util/Set") == 0) return reinterpret_cast<jclass>(&s.cSet);
            if (name && std::strcmp(name, "java/lang/String") == 0) return reinterpret_cast<jclass>(&s.cString);
            return nullptr;
        };
        fn.ExceptionCheck = [](JNIEnv* e) -> jboolean { return st(e).pendingException ? JNI_TRUE : JNI_FALSE; };
        fn.ExceptionClear = [](JNIEnv* e) { st(e).pendingException = false; };
        fn.PushLocalFrame = [](JNIEnv* e, jint cap) -> jint {
            auto& s = st(e);
            s.checkNoPending("PushLocalFrame");
            if (cap <= 0) return JNI_ERR;
            if (s.throwOnPushLocalFrame) s.pendingException = true;
            if (s.failPushLocalFrame) return JNI_ERR;
            ++s.localFrameDepth;
            return JNI_OK;
        };
        fn.PopLocalFrame = [](JNIEnv* e, jobject) -> jobject {
            auto& s = st(e);
            if (s.localFrameDepth <= 0) {
                s.jniViolation = true;
                s.violation = "PopLocalFrame without matching PushLocalFrame";
            } else {
                --s.localFrameDepth;
            }
            s.liveLocalRefs.clear();
            return nullptr;
        };
        fn.DeleteLocalRef = [](JNIEnv* e, jobject obj) {
            if (obj == nullptr) return;
            st(e).liveLocalRefs.erase(obj);
        };
        fn.GetObjectClass = [](JNIEnv* e, jobject obj) -> jclass {
            auto& s = st(e);
            s.checkNoPending("GetObjectClass");
            s.checkNonNull(obj, "GetObjectClass", "obj");
            if (!obj) return nullptr;
            auto* o = reinterpret_cast<FakeObj*>(obj);
            switch (o->kind) {
            case FakeObj::Kind::Activity: return reinterpret_cast<jclass>(&s.cActivity);
            case FakeObj::Kind::Intent: return reinterpret_cast<jclass>(&s.cIntent);
            case FakeObj::Kind::Bundle: return reinterpret_cast<jclass>(&s.cBundle);
            case FakeObj::Kind::KeySet: return reinterpret_cast<jclass>(&s.cSet);
            case FakeObj::Kind::String: return reinterpret_cast<jclass>(&s.cString);
            default: return nullptr;
            }
        };
        fn.IsInstanceOf = [](JNIEnv* e, jobject obj, jclass clazz) -> jboolean {
            auto& s = st(e);
            s.checkNoPending("IsInstanceOf");
            s.checkNonNull(clazz, "IsInstanceOf", "clazz");
            if (!obj || !clazz) return JNI_FALSE;
            auto* o = reinterpret_cast<FakeObj*>(obj);
            auto* c = reinterpret_cast<FakeClass*>(clazz);
            if (c == &s.cString) return o->kind == FakeObj::Kind::String ? JNI_TRUE : JNI_FALSE;
            return JNI_FALSE;
        };
        fn.GetMethodID = [](JNIEnv* e, jclass clazz, const char* name, const char*) -> jmethodID {
            auto& s = st(e);
            s.checkNoPending("GetMethodID");
            s.checkNonNull(clazz, "GetMethodID", "clazz");
            if (name && s.throwOnGetMethod == name) {
                s.pendingException = true;
                return nullptr;
            }
            if (!name) return nullptr;
            if (std::strcmp(name, "getIntent") == 0) return reinterpret_cast<jmethodID>(&s.mGetIntent);
            if (std::strcmp(name, "getExtras") == 0) return reinterpret_cast<jmethodID>(&s.mGetExtras);
            if (std::strcmp(name, "keySet") == 0) return reinterpret_cast<jmethodID>(&s.mKeySet);
            if (std::strcmp(name, "get") == 0) return reinterpret_cast<jmethodID>(&s.mGet);
            if (std::strcmp(name, "toArray") == 0) return reinterpret_cast<jmethodID>(&s.mToArray);
            return nullptr;
        };
        fn.GetStaticMethodID = [](JNIEnv* e, jclass clazz, const char* name, const char*) -> jmethodID {
            auto& s = st(e);
            s.checkNoPending("GetStaticMethodID");
            s.checkNonNull(clazz, "GetStaticMethodID", "clazz");
            if (name && s.throwOnGetMethod == name) {
                s.pendingException = true;
                return nullptr;
            }
            if (name && std::strcmp(name, "valueOf") == 0) return reinterpret_cast<jmethodID>(&s.mValueOf);
            return nullptr;
        };
        fn.CallObjectMethodV = [](JNIEnv* e, jobject obj, jmethodID mid, va_list args) -> jobject {
            auto& s = st(e);
            s.checkNoPending("CallObjectMethodV");
            s.checkNonNull(obj, "CallObjectMethodV", "obj");
            s.checkNonNull(mid, "CallObjectMethodV", "mid");
            auto* m = reinterpret_cast<FakeMethod*>(mid);
            if (!m) return nullptr;
            if (m->name == s.throwOnCall) {
                s.pendingException = true;
                return nullptr;
            }
            if (m == &s.mGetIntent) return s.nullIntent ? nullptr : s.makeObj(FakeObj::Kind::Intent);
            if (m == &s.mGetExtras) return s.nullBundle ? nullptr : s.makeObj(FakeObj::Kind::Bundle);
            if (m == &s.mKeySet) return s.makeObj(FakeObj::Kind::KeySet);
            if (m == &s.mToArray) return s.makeObj(FakeObj::Kind::KeyArray);
            if (m == &s.mGet) {
                jobject keyObj = va_arg(args, jobject);
                auto* k = reinterpret_cast<FakeObj*>(keyObj);
                if (k && !s.throwBundleGetOnKey.empty() && k->text == s.throwBundleGetOnKey) {
                    s.pendingException = true;
                    return nullptr;
                }
                for (const auto& entry : s.entries) {
                    if (k && entry.first == k->text) return s.makeObj(FakeObj::Kind::String, entry.second);
                }
                return nullptr;
            }
            return nullptr;
        };
        fn.CallStaticObjectMethodV = [](JNIEnv* e, jclass clazz, jmethodID mid, va_list args) -> jobject {
            auto& s = st(e);
            s.checkNoPending("CallStaticObjectMethodV");
            s.checkNonNull(clazz, "CallStaticObjectMethodV", "clazz");
            s.checkNonNull(mid, "CallStaticObjectMethodV", "mid");
            if (s.throwOnCall == "valueOf") {
                s.pendingException = true;
                return nullptr;
            }
            jobject valObj = va_arg(args, jobject);
            if (valObj == nullptr) return s.makeObj(FakeObj::Kind::String, "null");
            auto* v = reinterpret_cast<FakeObj*>(valObj);
            return s.makeObj(FakeObj::Kind::String, v->text);
        };
        fn.GetArrayLength = [](JNIEnv* e, jarray arr) -> jsize {
            auto& s = st(e);
            s.checkNoPending("GetArrayLength");
            s.checkNonNull(arr, "GetArrayLength", "arr");
            return static_cast<jsize>(s.entries.size());
        };
        fn.GetObjectArrayElement = [](JNIEnv* e, jobjectArray arr, jsize idx) -> jobject {
            auto& s = st(e);
            s.checkNoPending("GetObjectArrayElement");
            s.checkNonNull(arr, "GetObjectArrayElement", "arr");
            if (s.throwOnCall == "GetObjectArrayElement") {
                s.pendingException = true;
                return nullptr;
            }
            if (idx < 0 || static_cast<std::size_t>(idx) >= s.entries.size()) return nullptr;
            if (s.nonStringKey) return s.makeObj(FakeObj::Kind::NonString, "bad");
            return s.makeObj(FakeObj::Kind::String, s.entries[static_cast<std::size_t>(idx)].first);
        };
        fn.GetStringUTFChars = [](JNIEnv* e, jstring str, jboolean*) -> const char* {
            auto& s = st(e);
            s.checkNoPending("GetStringUTFChars");
            s.checkNonNull(str, "GetStringUTFChars", "str");
            if (!str) return nullptr;
            auto* o = reinterpret_cast<FakeObj*>(str);
            if (o->kind != FakeObj::Kind::String) {
                s.jniViolation = true;
                s.violation = "GetStringUTFChars called on non-String object";
                return nullptr;
            }
            if (s.throwGetStringUtfChars) {
                s.pendingException = true;
                return nullptr;
            }
            if (s.failGetStringUtfChars) return nullptr;
            ++s.activeUtfChars;
            return o->text.c_str();
        };
        fn.ReleaseStringUTFChars = [](JNIEnv* e, jstring, const char*) {
            --st(e).activeUtfChars;
        };
        env.functions = &fn;

        vmFn.GetEnv = [](JavaVM* v, void** outEnv, jint) -> jint {
            auto& me = self(v);
            *outEnv = me.state.returnNullEnvOnGetEnv ? nullptr : &me.env;
            return me.state.getEnvReturn;
        };
        vmFn.AttachCurrentThread = [](JavaVM* v, JNIEnv** outEnv, void*) -> jint {
            auto& me = self(v);
            me.state.attached = true;
            *outEnv = me.state.returnNullEnvOnAttach ? nullptr : &me.env;
            return me.state.attachReturn;
        };
        vmFn.DetachCurrentThread = [](JavaVM* v) -> jint {
            self(v).state.detached = true;
            return JNI_OK;
        };
        vm.functions = &vmFn;
    }

    jobject activity() {
        auto* o = new FakeObj{FakeObj::Kind::Activity, {}};
        state.pool.push_back(o);
        return reinterpret_cast<jobject>(o);
    }

    void checkClean() const {
        expect(!state.jniViolation, "no CheckJNI violation", state.violation);
        expect(!state.pendingException, "no pending Java exception left on JNIEnv");
        expect(state.localFrameDepth == 0, "local frames balanced");
        expect(state.liveLocalRefs.empty(), "no leaked local refs");
        expect(state.activeUtfChars == 0, "GetStringUTFChars/ReleaseStringUTFChars balanced");
    }
};

void readsExtrasAndDetaches() {
    FakeVmAndEnv f;
    std::vector<nexus::android::Extra> out;
    std::string why;
    const bool ok = nexus::android::readIntentExtras(&f.vm, f.activity(), &out, &why);
    expect(ok && out.size() == 2 && out[0].key == "server" && out[0].value == "me@studio" &&
               out[1].key == "lost" && out[1].value == "true",
           "reads intent extras cleanly", why);
    expect(f.state.attached && f.state.detached, "detaches when attached");
    f.checkClean();
}

void rejectsNullHandlesAndBadGetEnv() {
    FakeVmAndEnv f;
    std::vector<nexus::android::Extra> out;
    std::string why;
    expect(!nexus::android::readIntentExtras(nullptr, f.activity(), &out, &why) && !why.empty(), "null vm refused");
    expect(!nexus::android::readIntentExtras(&f.vm, nullptr, &out, &why) && !why.empty(), "null activity refused");

    f.state.getEnvReturn = JNI_EVERSION;
    f.state.returnNullEnvOnGetEnv = true;
    why.clear();
    expect(!nexus::android::readIntentExtras(&f.vm, f.activity(), &out, &why) && !why.empty(),
           "GetEnv JNI_EVERSION refused without dereferencing null env");
    f.checkClean();
}

void stopsImmediatelyOnFindClassException() {
    FakeVmAndEnv f;
    f.state.throwOnFindClass = "java/util/Set";
    std::vector<nexus::android::Extra> out;
    std::string why;
    expect(!nexus::android::readIntentExtras(&f.vm, f.activity(), &out, &why) &&
               why.find("java/util/Set") != std::string::npos,
           "FindClass exception caught and cleared before next JNI call", why);
    f.checkClean();
}

void stopsImmediatelyOnBundleGetBadParcelableException() {
    FakeVmAndEnv f;
    f.state.throwBundleGetOnKey = "lost";
    std::vector<nexus::android::Extra> out;
    std::string why;
    expect(!nexus::android::readIntentExtras(&f.vm, f.activity(), &out, &why) &&
               why.find("Bundle.get") != std::string::npos,
           "Bundle.get BadParcelableException stops before String.valueOf", why);
    f.checkClean();
}

void rejectsNonStringBundleKey() {
    FakeVmAndEnv f;
    f.state.nonStringKey = true;
    std::vector<nexus::android::Extra> out;
    std::string why;
    expect(!nexus::android::readIntentExtras(&f.vm, f.activity(), &out, &why) &&
               why.find("non-string") != std::string::npos,
           "non-string bundle key refused before GetStringUTFChars", why);
    f.checkClean();
}

void handlesGetStringUtfCharsFailureCleanly() {
    FakeVmAndEnv f;
    f.state.throwGetStringUtfChars = true;
    std::vector<nexus::android::Extra> out;
    std::string why;
    expect(!nexus::android::readIntentExtras(&f.vm, f.activity(), &out, &why), "GetStringUTFChars OOM refused");
    f.checkClean();

    FakeVmAndEnv f2;
    f2.state.failGetStringUtfChars = true;
    why.clear();
    expect(!nexus::android::readIntentExtras(&f2.vm, f2.activity(), &out, &why) && !why.empty(),
           "GetStringUTFChars null return refused");
    f2.checkClean();
}

void handlesPushLocalFrameFailure() {
    FakeVmAndEnv f;
    f.state.failPushLocalFrame = true;
    f.state.throwOnPushLocalFrame = true;
    std::vector<nexus::android::Extra> out;
    std::string why;
    expect(!nexus::android::readIntentExtras(&f.vm, f.activity(), &out, &why) && !why.empty(),
           "PushLocalFrame failure clears exception and skips PopLocalFrame");
    expect(f.state.attached && f.state.detached, "detaches after PushLocalFrame failure");
    f.checkClean();
}

} // namespace

int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> cases{
        {"readsExtrasAndDetaches", readsExtrasAndDetaches},
        {"rejectsNullHandlesAndBadGetEnv", rejectsNullHandlesAndBadGetEnv},
        {"stopsImmediatelyOnFindClassException", stopsImmediatelyOnFindClassException},
        {"stopsImmediatelyOnBundleGetBadParcelableException", stopsImmediatelyOnBundleGetBadParcelableException},
        {"rejectsNonStringBundleKey", rejectsNonStringBundleKey},
        {"handlesGetStringUtfCharsFailureCleanly", handlesGetStringUtfCharsFailureCleanly},
        {"handlesPushLocalFrameFailure", handlesPushLocalFrameFailure},
    };
    for (const auto& [name, run] : cases) {
        const int before = failures;
        run();
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    }
    return failures == 0 ? 0 : 1;
}
