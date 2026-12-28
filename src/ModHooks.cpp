#include "ModHooks.hpp"

#ifdef GEODE_IS_ANDROID64

#include "CrashFlag.hpp"
#include "HookDispatch.hpp"
#include "LastExit.hpp"
#include "Optimizer.hpp"

#include <Geode/cocos/platform/android/jni/JniHelper.h>
#include <map>
#include <optional>

using namespace geode::prelude;

// Geode 안의 TulipHook이 내보내는 tulip::hook::Handler::incrementIndex, decrementIndex.
// 이름이 바뀐 버전에서는 nullptr이 되고, 그러면 아무것도 바꾸지 않는다.
extern "C" {
    [[gnu::weak]] void _ZN5tulip4hook7Handler14incrementIndexEPNS0_14HandlerContentE(gro::HookDispatch::Content*);
    [[gnu::weak]] void _ZN5tulip4hook7Handler14decrementIndexEv();
}

namespace gro::hooks {
    namespace {
        constexpr int kTrialFrames = 300; // 이만큼 문제없이 돌면 안전한 것으로 본다

        HookDispatch s_dispatch;
        std::optional<HookDispatch::Handler> s_anyHandler;
        CrashFlag s_flag;
        std::string s_blocked; // 비어 있지 않으면 쓰지 않는 이유
        bool s_active = false;
        int s_trial = 0;
        int s_changed = 0;
        std::array<double, 2> s_cost {}; // 처리기를 한 번 거치는 시간(ns). 바꾸기 전, 후

        void eachHook(auto&& fn) {
            for (auto mod : Loader::get()->getAllMods()) {
                for (auto hook : mod->getHooks()) {
                    if (hook->isEnabled()) fn(mod, hook);
                }
            }
        }

        bool prepare(HookDispatch::Handler const& handler) {
            return s_dispatch.prepare(
                handler, &_ZN5tulip4hook7Handler14incrementIndexEPNS0_14HandlerContentE,
                &_ZN5tulip4hook7Handler14decrementIndexEv
            );
        }

        // 아직 바꾸지 않은 처리기를 모두 바꾼다
        void apply() {
            int changed = 0;
            eachHook([&](Mod*, Hook* hook) {
                auto handler = HookDispatch::find(hook->getAddress());
                if (!handler) return;
                if (!s_active) {
                    if (!prepare(*handler)) return;
                    s_anyHandler = handler;
                    s_active = true;
                    s_cost = HookDispatch::measure();
                }
                changed += HookDispatch::install(*handler);
            });
            if (!changed) return;
            s_changed += changed;
            log::info("Faster Mod Hooks: {} functions, {:.0f} -> {:.0f} ns per step", s_changed, s_cost[0], s_cost[1]);
        }

        // 표시가 남아 있어도 게임을 바로 닫은 것이면 튕긴 것이 아니다. 이유를 알 수 없으면 튕긴 것으로 본다.
        bool crashedLastTime() {
            if (!s_flag.blocked()) return false;
            using Kind = android::LastExit::Kind;
            auto exit = android::readLastExit(JniHelper::getJavaVM());
            return !exit || exit->kind == Kind::Crash || exit->kind == Kind::NotResponding;
        }
    }

    bool enabled() {
        static bool const v = opt::setting("opt-hooks");
        return v;
    }

    void onGameLoaded() {
        if (!enabled()) return;
        s_flag.open((Mod::get()->getSaveDir() / "hooks.flag").string());
        listenForSettingChanges<bool>("opt-hooks", [](bool) { s_flag.set(CrashFlag::Idle); });
        if (crashedLastTime()) {
            s_blocked = "crashed before";
            Notification::create("Faster Mod Hooks is off: it crashed last time", NotificationIcon::Warning, 4)->show();
        }
        else if (opt::crashed()) s_blocked = "off after a crash";
        else {
            s_flag.set(CrashFlag::Inside);
            s_trial = kTrialFrames;
            apply();
            if (!s_active) s_blocked = "not supported by this Geode version";
        }
        if (!s_blocked.empty()) log::warn("Faster Mod Hooks is off: {}", s_blocked);
    }

    void onLevelLoaded() {
        if (s_active) apply(); // 게임 도중에 새로 켜진 훅
    }

    void onFrame() {
        if (s_trial > 0 && --s_trial == 0) s_flag.set(CrashFlag::Idle);
        // 게임으로 돌아올 때 GL 스레드가 바뀔 수 있다. 그동안은 원래 함수가 대신 불린다.
        if (s_active && !s_dispatch.ready()) s_active = prepare(*s_anyHandler);
    }

    std::vector<Hooked> list() {
        std::map<std::uintptr_t, Hooked> found;
        eachHook([&](Mod* mod, Hook* hook) {
            auto handler = HookDispatch::find(hook->getAddress());
            if (!handler) return;
            auto [it, isNew] = found.try_emplace(handler->begin);
            auto& entry = it->second;
            std::string name = mod->getName();
            if (isNew) entry = { handler->begin, handler->end, std::string(hook->getDisplayName()), name };
            else if (entry.mods.find(name) == std::string::npos) entry.mods += ", " + name;
        });
        std::vector<Hooked> out;
        for (auto& [begin, entry] : found) out.push_back(std::move(entry));
        return out;
    }

    matjson::Value toJson() {
        auto out = matjson::Value::object();
        out["enabled"] = enabled();
        out["in_use"] = s_active;
        out["blocked"] = s_blocked;
        out["functions"] = s_changed;
        out["off_ns"] = s_cost[0];
        out["on_ns"] = s_cost[1];
        return out;
    }

    std::string summary() {
        if (!enabled()) return "";
        if (!s_blocked.empty()) return fmt::format("mod hooks: {}\n", s_blocked);
        return fmt::format("mod hooks: {} functions, {:.0f} -> {:.0f} ns per step\n", s_changed, s_cost[0], s_cost[1]);
    }
}

#endif
