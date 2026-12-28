#pragma once
// 안드로이드 11(API 30)부터 시스템이 기록하는 "앱이 지난번에 왜 종료되었는지"를 읽는다.
// android.app.ActivityManager.getHistoricalProcessExitReasons / android.app.ApplicationExitInfo

#include <Geode/platform/cplatform.h>

#ifdef GEODE_IS_ANDROID

#include <android/api-level.h>
#include <jni.h>
#include <algorithm>
#include <csignal>
#include <optional>

namespace gro::android {
    struct LastExit {
        enum class Kind { Other, OutOfMemory, Crash, NotResponding };
        Kind kind = Kind::Other;
        int reason = 0;
        int status = 0;
        int importance = 0; // 값이 작을수록 화면 앞에 있던 앱이다
        long memoryMb = 0;

        bool wasVisible() const { return importance <= 200; } // RunningAppProcessInfo.IMPORTANCE_VISIBLE
    };

    // 읽을 수 없으면 nullopt. Java 예외는 남기지 않는다.
    inline std::optional<LastExit> readLastExit(JavaVM* vm) {
        JNIEnv* env = nullptr;
        if (android_get_device_api_level() < 30 || !vm) return std::nullopt;
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || !env) return std::nullopt;
        if (env->PushLocalFrame(16) != JNI_OK) {
            env->ExceptionClear();
            return std::nullopt;
        }

        auto read = [env]() -> std::optional<LastExit> {
            auto ok = [env](auto value) {
                if (env->ExceptionCheck()) {
                    env->ExceptionClear();
                    return false;
                }
                return value != nullptr;
            };
            auto threads = env->FindClass("android/app/ActivityThread");
            if (!ok(threads)) return std::nullopt;
            auto currentApp = env->GetStaticMethodID(threads, "currentApplication", "()Landroid/app/Application;");
            if (!ok(currentApp)) return std::nullopt;
            auto app = env->CallStaticObjectMethod(threads, currentApp);
            if (!ok(app)) return std::nullopt;

            auto context = env->FindClass("android/content/Context");
            if (!ok(context)) return std::nullopt;
            auto getService = env->GetMethodID(context, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
            if (!ok(getService)) return std::nullopt;
            auto name = env->NewStringUTF("activity");
            if (!ok(name)) return std::nullopt;
            auto manager = env->CallObjectMethod(app, getService, name);
            if (!ok(manager)) return std::nullopt;

            auto managerClass = env->FindClass("android/app/ActivityManager");
            if (!ok(managerClass)) return std::nullopt;
            auto getReasons = env->GetMethodID(
                managerClass, "getHistoricalProcessExitReasons", "(Ljava/lang/String;II)Ljava/util/List;"
            );
            if (!ok(getReasons)) return std::nullopt;
            // null: 이 앱의 패키지, 0: 모든 pid, 1: 가장 최근 것 하나
            auto list = env->CallObjectMethod(manager, getReasons, nullptr, 0, 1);
            if (!ok(list)) return std::nullopt;

            auto listClass = env->FindClass("java/util/List");
            if (!ok(listClass)) return std::nullopt;
            auto size = env->GetMethodID(listClass, "size", "()I");
            if (!ok(size)) return std::nullopt;
            auto get = env->GetMethodID(listClass, "get", "(I)Ljava/lang/Object;");
            if (!ok(get)) return std::nullopt;
            if (env->CallIntMethod(list, size) < 1 || !ok(list)) return std::nullopt;
            auto info = env->CallObjectMethod(list, get, 0);
            if (!ok(info)) return std::nullopt;

            auto infoClass = env->FindClass("android/app/ApplicationExitInfo");
            if (!ok(infoClass)) return std::nullopt;
            auto number = [&](char const* method, auto call, char const* signature) -> std::optional<long> {
                auto id = env->GetMethodID(infoClass, method, signature);
                if (!ok(id)) return std::nullopt;
                auto value = static_cast<long>(call(id));
                if (!ok(id)) return std::nullopt;
                return value;
            };
            auto callInt = [&](jmethodID id) { return env->CallIntMethod(info, id); };
            auto callLong = [&](jmethodID id) { return env->CallLongMethod(info, id); };

            auto reason = number("getReason", callInt, "()I");
            if (!reason) return std::nullopt;
            LastExit out;
            out.reason = static_cast<int>(*reason);
            out.status = static_cast<int>(number("getStatus", callInt, "()I").value_or(0));
            out.importance = static_cast<int>(number("getImportance", callInt, "()I").value_or(1000));
            out.memoryMb = std::max(
                number("getRss", callLong, "()J").value_or(0), number("getPss", callLong, "()J").value_or(0)
            ) / 1024;

            // ApplicationExitInfo의 상수. 메모리 부족 종료를 따로 구분하지 못하는 기기는 SIGKILL로 알린다.
            constexpr int kSignaled = 2, kLowMemory = 3, kJavaCrash = 4, kNativeCrash = 5, kAnr = 6;
            if (out.reason == kLowMemory || (out.reason == kSignaled && out.status == SIGKILL)) {
                out.kind = LastExit::Kind::OutOfMemory;
            }
            else if (out.reason == kJavaCrash || out.reason == kNativeCrash || out.reason == kSignaled) {
                out.kind = LastExit::Kind::Crash;
            }
            else if (out.reason == kAnr) out.kind = LastExit::Kind::NotResponding;
            return out;
        };
        auto out = read();
        env->PopLocalFrame(nullptr);
        return out;
    }
}

#endif
