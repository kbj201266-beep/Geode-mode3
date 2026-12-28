#include "Moves.hpp"

#ifdef GEODE_IS_ANDROID

#include "AbTuner.hpp"
#include "Lookahead.hpp"
#include "Optimizer.hpp"
#include "Session.hpp"

#include <Geode/modify/GJBaseGameLayer.hpp>
#include <sys/mman.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>

using namespace geode::prelude;
using namespace gro;

// GJBaseGameLayer::updateObjectSection. 가상 함수표의 자리가 맞는지 확인하는 데 쓴다.
extern "C" void _ZN15GJBaseGameLayer19updateObjectSectionEP10GameObject();

namespace {
    // 움직이는 오브젝트는 수천 개이고 하나가 1KB를 넘어서, 원본은 오브젝트마다 메모리를 기다리는 데 시간을 대부분 쓴다.
    // 원본은 오브젝트를 옮길 때마다 가상 함수 updateObjectSection을 부르므로, 그때 몇 개 뒤의 오브젝트를 미리 부른다.
    // 미리 부르기는 캐시에만 영향을 주는 힌트라서 값이나 순서가 달라질 수 없다.

    constexpr unsigned kMinObjects = 4; // 이보다 작은 묶음은 미리 부를 새가 없다

    using UpdateSection = void (*)(GJBaseGameLayer*, GameObject*);
    UpdateSection s_updateSection = nullptr; // nullptr이면 가상 함수표를 바꾸지 못했다
    Lookahead<ccArray> s_lookahead;
    AbTuner s_tuner;

    // 이번 프레임에 잰 것
    double s_probeNs = 0;
    std::uint64_t s_probeObjects = 0;

    struct Stats {
        std::uint64_t frames = 0, calls = 0, objects = 0;
    };
    Stats s_window;

    void prefetch(CCObject* entry) {
        auto object = static_cast<GameObject*>(entry);
        __builtin_prefetch(object);
        __builtin_prefetch(&object->m_outerSectionIndex, 1);
        __builtin_prefetch(&object->m_tempOffsetXRelated);
        __builtin_prefetch(&object->m_isObjectRectDirty, 1);
        __builtin_prefetch(&object->m_positionX, 1);
        __builtin_prefetch(&object->m_lastPosition, 1);
    }

    void onUpdateSection(GJBaseGameLayer* self, GameObject* object) {
        if (s_lookahead.active()) s_lookahead.visit(object, prefetch);
        s_updateSection(self, object);
    }

    // 가상 함수표에서 updateObjectSection의 자리 (Itanium C++ ABI의 ARM 변형: adjust의 맨 아래 비트가 1이면 가상 함수)
    std::ptrdiff_t sectionSlot() {
        struct {
            std::ptrdiff_t offset, adjust;
        } raw;
        auto method = &GJBaseGameLayer::updateObjectSection;
        static_assert(sizeof(raw) == sizeof(method));
        std::memcpy(&raw, &method, sizeof(raw));
        return raw.adjust & 1 ? raw.offset / static_cast<std::ptrdiff_t>(sizeof(void*)) : -1;
    }

    // 주소가 들어 있는 메모리의 접근 권한. 모르면 -1.
    int protectionOf(std::uintptr_t address) {
        auto file = std::fopen("/proc/self/maps", "re");
        if (!file) return -1;
        int out = -1;
        char line[1024];
        while (out < 0 && std::fgets(line, sizeof(line), file)) {
            unsigned long long begin = 0, end = 0;
            char access[5] = "";
            if (std::sscanf(line, "%llx-%llx %4s", &begin, &end, access) != 3 || address < begin || address >= end) continue;
            out = (access[0] == 'r' ? PROT_READ : 0) | (access[1] == 'w' ? PROT_WRITE : 0) | (access[2] == 'x' ? PROT_EXEC : 0);
        }
        std::fclose(file);
        return out;
    }

    bool replace(void** slot, void* value) {
        auto address = reinterpret_cast<std::uintptr_t>(slot);
        auto page = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
        auto begin = reinterpret_cast<void*>(address & ~(page - 1));
        int protection = protectionOf(address);
        if (protection < 0) return false;
        bool locked = !(protection & PROT_WRITE);
        if (locked && mprotect(begin, page, protection | PROT_WRITE) != 0) return false;
        std::atomic_ref(*slot).store(value, std::memory_order_release);
        if (locked) mprotect(begin, page, protection);
        return true;
    }

    // PlayLayer의 가상 함수표에서 updateObjectSection만 바꾼다. 훅과 달리 거쳐 가는 비용이 없다.
    void install(PlayLayer* layer) {
        if (s_updateSection) return;
        auto slot = sectionSlot();
        if (slot < 0) return;
        auto entry = *reinterpret_cast<void***>(layer) + slot;
        if (*entry != reinterpret_cast<void*>(&_ZN15GJBaseGameLayer19updateObjectSectionEP10GameObject)) {
            return log::warn("Faster Moving Objects: unexpected virtual table");
        }
        s_updateSection = reinterpret_cast<UpdateSection>(*entry);
        if (!replace(entry, reinterpret_cast<void*>(&onUpdateSection))) s_updateSection = nullptr;
    }

    bool available() { return moves::enabled() && s_updateSection && !opt::crashed(); }
}

class $modify(OptMoves, GJBaseGameLayer) {
    static void onModify(auto& self) {
        expectHooks(self, { "GJBaseGameLayer::moveObjects" }, moves::enabled());
    }

    void moveObjects(CCArray* objects, double dx, double dy, bool lockPlayerY) {
        auto list = objects ? objects->data : nullptr;
        if (!list || list->num < kMinObjects || !available()) return GJBaseGameLayer::moveObjects(objects, dx, dy, lockPlayerY);
        ++s_window.calls;
        s_window.objects += list->num;

        auto outer = s_lookahead;
        bool probing = s_tuner.probing();
        auto count = list->num;
        std::chrono::steady_clock::time_point start;
        if (probing) start = std::chrono::steady_clock::now();
        if (s_tuner.active()) s_lookahead.begin(list, prefetch);
        else s_lookahead.end();

        GJBaseGameLayer::moveObjects(objects, dx, dy, lockPlayerY);

        s_lookahead = outer;
        if (probing) {
            s_probeNs += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
            s_probeObjects += count;
        }
    }
};

namespace gro::moves {
    bool enabled() {
        static bool const v = opt::setting("opt-moves");
        return v;
    }

    void onLevelLoaded() {
        s_tuner.restart();
        if (enabled() && !opt::crashed()) {
            if (auto layer = PlayLayer::get()) install(layer);
        }
    }

    bool probing() { return s_tuner.probing(); }

    void endFrame(bool mayProbe) {
        if (!available()) return;
        ++s_window.frames;
        // 프레임마다 움직이는 수가 다르므로 오브젝트 하나에 든 시간으로 비교한다
        if (s_probeObjects) s_tuner.add(s_probeNs / static_cast<double>(s_probeObjects));
        s_probeNs = 0;
        s_probeObjects = 0;
        s_tuner.endFrame(mayProbe);
    }

    matjson::Value toJson() {
        auto out = matjson::Value::object();
        out["enabled"] = enabled();
        out["available"] = available();
        out["measured"] = s_tuner.decided();
        out["in_use"] = s_tuner.chosen();
        out["off_ns"] = s_tuner.offMs();
        out["on_ns"] = s_tuner.onMs();
        return out;
    }

    std::string summary() {
        if (!enabled()) return "";
        if (!available()) return "moving objects: not supported\n";
        auto w = std::exchange(s_window, {});
        auto n = static_cast<double>(std::max<std::uint64_t>(w.frames, 1));
        auto out = fmt::format(
            "moving: {:.0f} objects in {:.0f} groups | prefetch ", static_cast<double>(w.objects) / n,
            static_cast<double>(w.calls) / n
        );
        if (!s_tuner.decided()) return out + "measuring\n";
        return out + fmt::format(
            "{} ({:.0f} -> {:.0f} ns each)\n", s_tuner.chosen() ? "in use" : "not faster", s_tuner.offMs(), s_tuner.onMs()
        );
    }
}

#endif
