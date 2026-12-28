#pragma once
// Stats를 켠 동안 레벨 안에서 CPU 시간이 어디에 드는지 재고, 결과를 파일로 남긴다. 안드로이드에서만 동작한다.

#include <Geode/platform/cplatform.h>
#include <string>

namespace gro::cpu {
#ifdef GEODE_IS_ANDROID
    void setActive(bool on);
    void onLevelLoaded();
    // GL 스레드에서 프레임마다. workMs는 기다린 시간을 뺀 값
    void onFrame(double frameMs, double workMs);
    std::string summary(); // 오버레이용
    // 새로 모인 것이 충분하면 저장한다
    void saveReport();
#else
    inline void setActive(bool) {}
    inline void onLevelLoaded() {}
    inline void onFrame(double, double) {}
    inline std::string summary() { return ""; }
    inline void saveReport() {}
#endif
}
