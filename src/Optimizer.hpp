#pragma once
#include <Geode/Geode.hpp>

namespace gro::opt {
    void onGameLoaded();
    void onLevelLoaded();
    void endFrame();
    // 이번 프레임에서 CPU가 일한 시간. 안드로이드에서 스레드와 클럭을 맞추는 데 쓴다.
    void reportWork(double cpuMs);

    bool anyEnabled();
    matjson::Value toJson();
    std::string summary(); // 오버레이용. 부를 때마다 통계를 새로 모은다.
}
