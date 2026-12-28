#pragma once
// 짧은 작업을 나눠 돌리는 작은 스레드 풀. 부르는 스레드도 함께 일하고, 모든 조각이 끝나야 돌아온다.
// 늦게 깨어난 작업자를 기다리지 않으므로 코어가 바쁠 때도 최악의 경우 혼자 다 처리한 것과 비슷하다.
// 게임/Geode에 의존하지 않는다 (tests/test_core.cpp 로 검증).

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace gro {
    class WorkerPool {
    public:
        // setup은 각 작업 스레드가 시작할 때 그 스레드에서 한 번 불린다
        explicit WorkerPool(unsigned workers, void (*setup)() = nullptr) {
            for (unsigned i = 0; i < workers; ++i) {
                m_threads.emplace_back([this, setup] {
                    if (setup) setup();
                    workerLoop();
                });
            }
        }
        ~WorkerPool() {
            m_stop.store(true);
            m_state.fetch_add(std::uint64_t { 1 } << kGenShift);
            m_state.notify_all();
            for (auto& t : m_threads) t.join();
        }
        WorkerPool(WorkerPool const&) = delete;
        WorkerPool& operator=(WorkerPool const&) = delete;

        std::size_t workers() const { return m_threads.size(); }

        // fn(begin, end)를 겹치지 않는 구간들에 대해 한 번씩 부른다. 한 스레드에서만 호출할 것.
        template <class Fn>
        void parallelFor(std::size_t count, std::size_t grain, Fn const& fn) {
            if (count == 0) return;
            constexpr auto kMaxChunks = static_cast<std::size_t>(kMask);
            grain = std::max(grain, (count + kMaxChunks - 1) / kMaxChunks); // 조각 수가 필드 폭을 넘지 않게
            std::uint64_t chunks = (count + grain - 1) / grain;
            if (chunks == 1 || m_threads.empty()) return fn(std::size_t { 0 }, count);

            m_call = [](void const* ctx, std::size_t b, std::size_t e) { (*static_cast<Fn const*>(ctx))(b, e); };
            m_context = &fn;
            m_count = count;
            m_grain = grain;
            m_done.store(0, std::memory_order_relaxed);
            auto gen = (m_state.load(std::memory_order_relaxed) >> kGenShift) + 1;
            m_state.store((gen << kGenShift) | (chunks << kTotalShift), std::memory_order_release);
            m_state.notify_all();

            while (runChunk()) {}
            while (m_done.load(std::memory_order_acquire) != chunks) std::this_thread::yield();
        }

    private:
        // state = [세대 24비트 | 조각 수 20비트 | 다음 조각 20비트]
        // 한 값으로 묶어 CAS하므로, 늦게 깨어난 작업자가 다음 작업의 조각을 잘못 집을 수 없다.
        static constexpr int kTotalShift = 20;
        static constexpr int kGenShift = 40;
        static constexpr std::uint64_t kMask = (1u << 20) - 1;

        bool runChunk() {
            auto s = m_state.load(std::memory_order_acquire);
            while ((s & kMask) < ((s >> kTotalShift) & kMask)) {
                if (!m_state.compare_exchange_weak(s, s + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
                    continue;
                }
                // 이 조각이 끝나기 전에는 parallelFor가 돌아가지 않으므로 작업 정보는 그대로다
                std::size_t begin = static_cast<std::size_t>(s & kMask) * m_grain;
                m_call(m_context, begin, std::min(begin + m_grain, m_count));
                m_done.fetch_add(1, std::memory_order_release);
                return true;
            }
            return false;
        }

        void workerLoop() {
            while (!m_stop.load()) {
                if (runChunk()) continue;
                auto s = m_state.load(std::memory_order_acquire);
                if ((s & kMask) < ((s >> kTotalShift) & kMask)) continue;
                for (int spin = 0; spin < 200 && m_state.load(std::memory_order_relaxed) == s; ++spin) {
                    std::this_thread::yield(); // 한 프레임 안의 다음 배치를 위해 잠깐 깨어 있는다
                }
                if (!m_stop.load()) m_state.wait(s, std::memory_order_acquire);
            }
        }

        std::atomic<std::uint64_t> m_state { 0 };
        std::atomic<std::uint64_t> m_done { 0 };
        std::atomic<bool> m_stop { false };
        void (*m_call)(void const*, std::size_t, std::size_t) = nullptr;
        void const* m_context = nullptr;
        std::size_t m_count = 0;
        std::size_t m_grain = 1;
        std::vector<std::thread> m_threads;
    };
}
