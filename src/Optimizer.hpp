#pragma once
#include <Geode/Geode.hpp>

namespace gro::opt {
    void onGameLoaded();
    void onLevelLoaded();
    void endFrame();
    // 이번 프레임에서 CPU가 일한 시간. 안드로이드에서 스레드와 클럭을 맞추는 데 쓴다.
    void reportWork(double cpuMs);

    // 최적화를 켰고 그 안의 key 설정도 켜져 있는지
    bool setting(char const* key);
    // 레벨에서 튕긴 적이 있어 게임의 데이터를 만지는 기능을 쓰지 않는지
    bool crashed();

    bool anyEnabled();
    matjson::Value toJson();
    std::string summary(); // 오버레이용. 부를 때마다 통계를 새로 모은다.
}
