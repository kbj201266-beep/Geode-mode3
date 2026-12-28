#pragma once
// 움직이는 오브젝트를 처리하는 시간을 줄인다. 게임이 하는 계산은 그대로 두고, 곧 쓸 오브젝트의 메모리만 미리 캐시에 올린다.

#include <Geode/Geode.hpp>
#include <string>

namespace gro::moves {
#ifdef GEODE_IS_ANDROID
    bool enabled();
    void onLevelLoaded();
    bool probing();
    void endFrame(bool mayProbe);
    matjson::Value toJson();
    std::string summary(); // 오버레이용. 부를 때마다 통계를 새로 모은다.
#else
    inline bool enabled() { return false; }
    inline void onLevelLoaded() {}
    inline bool probing() { return false; }
    inline void endFrame(bool) {}
    inline matjson::Value toJson() { return nullptr; }
    inline std::string summary() { return ""; }
#endif
}
