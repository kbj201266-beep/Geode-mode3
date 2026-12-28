#pragma once
// 최적화를 켠 프레임과 끈 프레임을 번갈아 실행해 비용을 재고, 확실히 빠를 때만 켜 둔다.
// 게임/Geode에 의존하지 않는다 (tests/test_core.cpp 로 검증).

#include <array>
#include <cstddef>

namespace gro {
    class AbTuner {
    public:
        static constexpr int kBlock = 8;           // 같은 설정을 유지하는 프레임 수
        static constexpr int kSkip = 2;            // 블록 앞부분은 이전 설정의 영향이 남아 버린다
        static constexpr int kBlocks = 8;          // 끔/켬을 4번씩
        static constexpr int kHoldFrames = 600;    // 결정을 유지하는 프레임 수
        static constexpr int kMaxIdle = 30;        // 잴 대상이 이만큼 없으면 측정을 그만두고
        static constexpr int kIdleHold = 120;      // 이만큼 쉬었다가 다시 본다
        static constexpr double kMinGain = 0.03;   // 3% 이상 빨라야 켠다

        // 이번 프레임에 최적화를 쓸 것인가
        bool active() const { return m_probing ? (m_frame / kBlock) % 2 == 1 : m_chosen; }
        bool probing() const { return m_probing; }
        bool chosen() const { return m_chosen; }
        bool decided() const { return m_decided; }
        double offMs() const { return m_lastMean[0]; }
        double onMs() const { return m_lastMean[1]; }

        // 측정 중인 프레임에서 대상 작업에 걸린 시간
        void add(double ms) {
            m_frameMs += ms;
            m_sampled = true;
        }

        // mayProbe: 다른 튜너가 측정 중이면 false를 넘겨 서로 섞이지 않게 한다
        void endFrame(bool mayProbe) {
            if (!m_probing) {
                if (m_hold > 0) --m_hold;
                else if (mayProbe) beginProbe();
                return;
            }
            double ms = m_frameMs;
            bool sampled = m_sampled;
            m_frameMs = 0;
            m_sampled = false;
            if (!sampled) { // 대상 작업이 없던 프레임(메뉴 등)은 세지 않는다
                if (++m_idle >= kMaxIdle) {
                    m_probing = false; // 다른 튜너가 잴 수 있게 비켜 준다
                    m_hold = kIdleHold;
                }
                return;
            }
            m_idle = 0;

            if (m_frame % kBlock >= kSkip) {
                auto side = static_cast<std::size_t>(active());
                m_sum[side] += ms;
                ++m_count[side];
            }
            if (++m_frame < kBlock * kBlocks) return;

            for (std::size_t i = 0; i < 2; ++i) m_lastMean[i] = m_sum[i] / m_count[i];
            m_chosen = m_lastMean[1] < m_lastMean[0] * (1 - kMinGain);
            m_decided = true;
            m_probing = false;
            m_hold = kHoldFrames;
        }

        // 새 레벨에 들어가면 처음부터 다시 판단한다
        void restart() { *this = {}; }

    private:
        void beginProbe() {
            m_probing = true;
            m_frame = 0;
            m_idle = 0;
            m_sum = {};
            m_count = {};
            m_frameMs = 0;
            m_sampled = false;
        }

        bool m_probing = false;
        bool m_chosen = false;
        bool m_decided = false;
        bool m_sampled = false;
        int m_frame = 0;
        int m_hold = 0;
        int m_idle = 0;
        double m_frameMs = 0;
        std::array<double, 2> m_sum {};
        std::array<int, 2> m_count {};
        std::array<double, 2> m_lastMean {};
    };
}
