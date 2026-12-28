// 게임 없이 돌릴 수 있는 부분(통계 계산, 스코프 타이머)의 검증.
#include "../src/AbTuner.hpp"
#include "../src/FrameStats.hpp"
#include "../src/Profiler.hpp"
#include "../src/WorkerPool.hpp"

#include <cstdio>
#include <cstdlib>
#include <thread>

static void check(bool ok, char const* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) std::exit(1);
}
static bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) < eps; }

int main() {
    using namespace gro;

    // 990프레임 10ms + 10프레임 50ms: 느린 1%는 정확히 50ms 프레임들
    std::vector<double> f(990, 10.0);
    f.insert(f.begin() + 300, 10, 50.0);
    auto s = computeStats(f);
    check(s.frames == 1000, "프레임 수");
    check(near(s.seconds, 10.4), "전체 시간");
    check(near(s.avgFps, 1000 / 10.4), "평균 FPS는 프레임 수 / 시간");
    check(near(s.low1Fps, 20), "1% low");
    check(near(s.low01Fps, 20), "0.1% low");
    check(near(s.medianMs, 10) && near(s.p99Ms, 10) && near(s.maxMs, 50), "중앙값, p99, 최대");
    check(computeStats({}).frames == 0, "빈 입력");
    check(near(computeStats({ 4.0 }).low1Fps, 250), "프레임 1개");
    check(near(median({ 3, 1, 2 }), 2) && near(median({ 4, 1, 2, 3 }), 2.5), "median");

    auto sleep = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    {
        Profiler::Timer outer(Scope::GameUpdate);
        sleep(20);
        {
            Profiler::Timer inner(Scope::Visibility);
            sleep(30);
            Profiler::Timer again(Scope::Visibility); // 재귀
            sleep(10);
        }
    }
    auto t = Profiler::get().takeFrame();
    auto& outer = t[static_cast<std::size_t>(Scope::GameUpdate)];
    auto& inner = t[static_cast<std::size_t>(Scope::Visibility)];
    check(inner.calls == 2 && outer.calls == 1, "호출 횟수");
    check(near(outer.exclusiveMs + inner.exclusiveMs, outer.inclusiveMs), "순수 시간의 합 == 전체 시간");
    check(near(inner.exclusiveMs, inner.inclusiveMs), "재귀 호출을 이중 계산하지 않음");
    check(inner.inclusiveMs >= 40 && outer.exclusiveMs >= 20 && outer.exclusiveMs < 40, "시간 배분");
    check(Profiler::get().takeFrame()[static_cast<std::size_t>(Scope::GameUpdate)].calls == 0, "프레임마다 초기화");

    // 켠 쪽이 느리거나 비슷하면 끄고, 확실히 빠르면 켠다
    auto tune = [](double off, double on) {
        AbTuner t;
        for (int i = 0; i < 200; ++i) {
            if (t.probing()) t.add(t.active() ? on : off);
            t.endFrame(true);
        }
        return t;
    };
    check(tune(1.0, 0.5).active(), "빠른 최적화는 켠다");
    check(!tune(1.0, 1.5).active(), "느린 최적화는 끈다");
    check(!tune(1.0, 0.99).active(), "차이가 3% 미만이면 원본을 쓴다");
    check(near(tune(1.0, 0.5).offMs(), 1) && near(tune(1.0, 0.5).onMs(), 0.5), "비용을 올바른 쪽에 기록");
    {
        AbTuner idle;
        for (int i = 0; i < 1000; ++i) idle.endFrame(true); // 대상 작업이 없는 메뉴 화면
        check(!idle.decided(), "측정값 없이 결정하지 않음");
        AbTuner blocked;
        for (int i = 0; i < 1000; ++i) blocked.endFrame(false);
        check(!blocked.probing(), "다른 튜너가 측정 중이면 기다림");
    }

    // 모든 원소가 정확히 한 번씩, parallelFor가 돌아오기 전에 처리되어야 한다
    {
        WorkerPool pool(3);
        bool ok = true;
        for (int round = 0; round < 20000 && ok; ++round) {
            std::vector<int> hits(static_cast<std::size_t>(round % 700), 0);
            pool.parallelFor(hits.size(), 1 + round % 64, [&](std::size_t b, std::size_t e) {
                for (auto i = b; i < e; ++i) ++hits[i];
            });
            for (int h : hits) ok &= h == 1;
        }
        check(ok, "스레드 풀: 20000회 반복, 누락과 중복 없음");
        std::vector<int> big(3'000'000, 0); // 조각 수가 필드 폭을 넘는 경우
        pool.parallelFor(big.size(), 1, [&](std::size_t b, std::size_t e) {
            for (auto i = b; i < e; ++i) ++big[i];
        });
        check(std::ranges::all_of(big, [](int h) { return h == 1; }), "스레드 풀: 큰 작업");
    }
    { WorkerPool none(0); int n = 0; none.parallelFor(10, 2, [&](std::size_t b, std::size_t e) { n += int(e - b); }); check(n == 10, "작업자 0개"); }
}
