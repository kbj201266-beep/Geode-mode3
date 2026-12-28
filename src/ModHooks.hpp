#pragma once
// 모드들이 게임 함수에 건 훅을 찾아, 거쳐 가는 비용을 줄이고 어디에 걸려 있는지 알려 준다.
// 훅이 부르는 모드의 코드와 그 순서는 바꾸지 않는다. 64비트 안드로이드에서만 동작한다.

#include <Geode/Geode.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace gro::hooks {
    // 훅이 하나 이상 걸린 함수
    struct Hooked {
        std::uintptr_t begin, end; // 훅 처리기 코드가 있는 구간
        std::string function;
        std::string mods; // 쉼표로 이은 모드 이름
    };

#ifdef GEODE_IS_ANDROID64
    bool enabled();
    void onGameLoaded();
    void onLevelLoaded();
    void onFrame();
    std::vector<Hooked> list();
    matjson::Value toJson();
    std::string summary(); // 오버레이용
#else
    inline bool enabled() { return false; }
    inline void onGameLoaded() {}
    inline void onLevelLoaded() {}
    inline void onFrame() {}
    inline std::vector<Hooked> list() { return {}; }
    inline matjson::Value toJson() { return nullptr; }
    inline std::string summary() { return ""; }
#endif
}
