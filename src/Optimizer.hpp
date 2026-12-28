#pragma once
#include <Geode/Geode.hpp>

namespace gro::opt {
    // 설정은 게임을 켤 때 한 번 읽는다. 꺼져 있으면 훅 자체를 설치하지 않는다.
    bool streamEnabled();
    bool parallelEnabled();
    bool perfHintEnabled();
    bool anyEnabled();

    void onLevelLoaded();
    void endFrame();
    // 안드로이드: 이번 프레임에서 CPU가 일한 시간을 시스템에 알린다. 그 외 플랫폼에서는 아무 일도 하지 않는다.
    void reportWork(double cpuMs);

    matjson::Value toJson();
    std::string summary(); // 오버레이용 한 줄
}
