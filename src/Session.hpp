#pragma once
// 프레임마다 측정값을 모으고, 벤치마크 실행(반복 측정)을 진행하고, 결과를 저장한다.

#include "FrameStats.hpp"
#include "GLCounters.hpp"
#include "GpuTimer.hpp"
#include "Profiler.hpp"

#include <Geode/Geode.hpp>
#include <chrono>
#include <string>
#include <vector>

namespace gro {
    // 여러 프레임의 합계. 평균은 출력할 때 frames로 나눈다.
    struct Totals {
        std::uint64_t frames = 0;
        double frameMs = 0;
        double swapMs = 0;
        ScopeTable scopes {};
        GLFrame gl;
        double gpuSpanMs = 0;
        double gpuLagMs = 0;
        std::uint64_t gpuFrames = 0;
        double activeObjects = 0;
        std::uint64_t quads = 0;
    };

    struct Run {
        std::string result; // "ok", "level_complete", "died", "paused" 등
        bool valid = false;
        std::vector<double> frameMs;
        Totals totals; // 프로파일 모드에서만 채운다
        double intervalMs = 0;
    };

    class Session {
    public:
        static Session& get();

        // onModify에서 부른다. 게임을 켤 때 한 번 정해지고 실행 중에는 바뀌지 않는다.
        static bool profiling();
        void reportMissingHook(std::string_view name);

        void onGameLoaded();
        // 프레임 순서: beginGpu -> (그리기) -> endGpu -> 화면 교체 -> onFrame
        void beginGpu();
        void endGpu();
        void onFrame(double swapMs);

        void toggleBenchmark();
        // 일시정지 메뉴의 버튼용. true를 돌려주면 부른 쪽이 레벨을 재시작해야 한다.
        bool toggleBenchmarkFromPause();
        void toggleOverlay();

        void onLevelReset();
        void onPlayerDied();
        void onLevelComplete();
        void onPause();
        void onQuit();

    private:
        enum class State { Idle, WaitReset, Seek, Recording };
        using Clock = std::chrono::steady_clock;

        bool start();
        void stop(std::string_view reason);
        void endRun(std::string_view result, bool valid);
        void requestReset();
        void save(std::string_view reason);
        void updateOverlay();

        State m_state = State::Idle;
        Clock::time_point m_lastPresent {};
        double m_levelTimeAtReset = 0;
        double m_segmentStart = 0;
        double m_segmentLength = 0;
        std::size_t m_targetRuns = 0;
        Run m_run;
        std::vector<Run> m_runs;
        std::vector<std::string> m_missingHooks;

        GpuTimer m_gpu;
        Totals m_live; // 오버레이용. 0.5초마다 초기화
        geode::Ref<cocos2d::CCLabelBMFont> m_label;
        bool m_overlay = false;
    };

    // $modify는 이름이 틀린 함수를 조용히 무시할 수 있으므로, 기대한 훅이 실제로 있는지 확인해 기록한다.
    // enable이 false면 훅을 설치하지 않는다.
    void expectHooks(auto& self, std::initializer_list<std::string_view> names, bool enable) {
        for (auto name : names) {
            if (auto hook = self.getHook(name)) {
                if (!enable) hook.unwrap()->setAutoEnable(false);
            }
            else {
                Session::get().reportMissingHook(name);
            }
        }
    }
}
