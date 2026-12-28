#pragma once
// 프레임 시간 통계. 게임/Geode에 의존하지 않으므로 tests/ 에서 단독으로 검증한다.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <vector>

namespace gro {
    struct FrameStats {
        std::size_t frames = 0;
        double seconds = 0;
        double avgFps = 0;      // 프레임 수 / 전체 시간. 순간 FPS의 평균이 아니다.
        double low1Fps = 0;     // 가장 느린 1% 프레임의 평균 시간의 역수
        double low01Fps = 0;    // 가장 느린 0.1%
        double medianMs = 0;
        double p99Ms = 0;
        double maxMs = 0;
    };

    // 가장 느린 fraction 만큼의 프레임(최소 1개)의 평균 FPS. sorted는 오름차순.
    inline double lowFps(std::vector<double> const& sorted, double fraction) {
        if (sorted.empty()) return 0;
        // 1000 * 0.01 이 10.000000000000002 처럼 되어 한 프레임 더 세는 것을 막는다.
        auto count = static_cast<std::size_t>(std::ceil(sorted.size() * fraction - 1e-9));
        count = std::clamp<std::size_t>(count, 1, sorted.size());
        double sum = std::accumulate(sorted.end() - static_cast<std::ptrdiff_t>(count), sorted.end(), 0.0);
        return sum > 0 ? 1000.0 * static_cast<double>(count) / sum : 0;
    }

    // nearest-rank 백분위수. sorted는 오름차순.
    inline double percentile(std::vector<double> const& sorted, double p) {
        if (sorted.empty()) return 0;
        auto rank = static_cast<std::size_t>(std::ceil(sorted.size() * p - 1e-9));
        return sorted[std::clamp<std::size_t>(rank, 1, sorted.size()) - 1];
    }

    inline FrameStats computeStats(std::vector<double> frameMs) {
        FrameStats s;
        if (frameMs.empty()) return s;
        std::sort(frameMs.begin(), frameMs.end());
        double total = std::accumulate(frameMs.begin(), frameMs.end(), 0.0);
        s.frames = frameMs.size();
        s.seconds = total / 1000.0;
        s.avgFps = total > 0 ? 1000.0 * static_cast<double>(s.frames) / total : 0;
        s.low1Fps = lowFps(frameMs, 0.01);
        s.low01Fps = lowFps(frameMs, 0.001);
        s.medianMs = percentile(frameMs, 0.5);
        s.p99Ms = percentile(frameMs, 0.99);
        s.maxMs = frameMs.back();
        return s;
    }

    inline double median(std::vector<double> v) {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        auto mid = v.size() / 2;
        return v.size() % 2 ? v[mid] : (v[mid - 1] + v[mid]) / 2;
    }
}
