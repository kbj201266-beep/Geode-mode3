#pragma once
#include <Geode/Geode.hpp>

// 그림을 조금 바꾸는 대신 빨라지는 선택 옵션. 기본값(100%)에서는 원본 그대로 그린다.
namespace gro::quality {
    void onGameLoaded();
    void onLevelLoaded();
    void disable(std::string reason); // 이번 실행에서는 쓰지 않는다

    int resolution(); // 레벨을 그리는 해상도(%). 쓰지 않으면 100
    int particles();  // 파티클 양(%)
    std::string summary();
}
