// 게임 없이 돌릴 수 있는 부분(통계 계산, 스코프 타이머, 정렬, 스레드 풀 등)의 검증.
// g++ -std=c++23 -O2 tests/test_core.cpp -pthread -o test_core && ./test_core
#include "../src/AbTuner.hpp"
#include "../src/BatchSort.hpp"
#include "../src/FrameStats.hpp"
#include "../src/Lookahead.hpp"
#include "../src/Profiler.hpp"
#include "../src/QuadCull.hpp"
#include "../src/WorkerPool.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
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

    // 정렬: 원본(cocos)의 삽입 정렬과 같은 순서여야 한다
    {
        struct Node { int z; unsigned arrival; };
        std::mt19937 rng(7);
        bool same = true, untouched = true;
        for (int round = 0; round < 3000 && same; ++round) {
            std::vector<Node> nodes(rng() % 200);
            for (std::size_t i = 0; i < nodes.size(); ++i) {
                // 앞 80%는 정렬되어 있고 뒤에 새 오브젝트가 붙은 상황, 음수 z와 겹치는 키 포함
                nodes[i] = { int(rng() % 9) - 4, round % 3 ? unsigned(i) : unsigned(rng() % 20) };
            }
            auto before = [](Node const& a, Node const& b) { return a.z < b.z || (a.z == b.z && a.arrival < b.arrival); };
            std::stable_sort(nodes.begin(), nodes.begin() + nodes.size() * 8 / 10, before);
            std::vector<Node*> ours, original;
            for (auto& node : nodes) ours.push_back(&node);
            original = ours;
            for (std::size_t i = 1; i < original.size(); ++i) {
                auto item = original[i];
                auto j = i;
                for (; j > 0 && before(*item, *original[j - 1]); --j) original[j] = original[j - 1];
                original[j] = item;
            }
            static NearlySorted<Node*> sorter;
            auto key = [](Node* node) { return sortKey(node->z, node->arrival); };
            sorter.sort(ours.data(), ours.size(), key);
            same = ours == original;
            untouched &= !sorter.sort(ours.data(), ours.size(), key);
        }
        check(same, "정렬: 원본 삽입 정렬과 같은 순서");
        check(untouched, "정렬: 이미 정렬된 배열은 건드리지 않음");
        check(sortKey(-1, 0xffffffffu) < sortKey(0, 0) && sortKey(0, 0xffffffffu) < sortKey(1, 0), "정렬: zOrder가 우선");
    }

    // 안 보이는 쿼드 빼기 (픽셀 비교는 test_gl.cpp)
    {
        using namespace cull;
        static_assert(sizeof(Quad) == 96);
        auto quad = [](float x, float y, float size, std::uint8_t c, std::uint8_t a) {
            Quad q {};
            for (int i = 0; i < 4; ++i) q.v[i] = { x + size * float(i & 1), y + size * float(i >> 1), 0, c, c, c, a, 0, 0 };
            return q;
        };
        float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        Frustum f(identity);
        check(!f.outside(quad(-0.5f, -0.5f, 1, 9, 9)), "화면 안");
        check(!f.outside(quad(-50, -50, 100, 9, 9)), "화면을 완전히 덮는 큰 쿼드");
        check(!f.outside(quad(0.99f, 0, 5, 9, 9)) && !f.outside(quad(1.001f, 0, 5, 9, 9)), "가장자리에 걸친 쿼드는 남김");
        check(f.outside(quad(1.1f, 0, 1, 9, 9)) && f.outside(quad(-3, 0, 1, 9, 9)), "좌우 바깥");
        check(f.outside(quad(0, 1.1f, 1, 9, 9)) && f.outside(quad(0, -3, 1, 9, 9)), "위아래 바깥");
        check(!f.outside(quad(std::numeric_limits<float>::quiet_NaN(), 0, 1, 9, 9)), "NaN은 원본에 맡김");
        check(collapsed(quad(0, 0, 0, 9, 9)) && !collapsed(quad(0, 0, 0.001f, 9, 9)), "넓이 0");

        auto normal = blendOf(1, 0x303), alpha = blendOf(0x302, 0x303), add = blendOf(0x302, 1), addPre = blendOf(1, 1);
        check(transparent(quad(0, 0, 1, 0, 0), normal) && transparent(quad(0, 0, 1, 0, 0), addPre), "투명: 미리 곱한 색");
        check(!transparent(quad(0, 0, 1, 9, 0), normal) && !transparent(quad(0, 0, 1, 9, 0), addPre), "알파 0이라도 색이 더해지면 남김");
        check(transparent(quad(0, 0, 1, 9, 0), alpha) && transparent(quad(0, 0, 1, 9, 0), add), "투명: 알파 0");
        check(!transparent(quad(0, 0, 1, 9, 1), alpha), "알파 1은 남김");
        check(!transparent(quad(0, 0, 1, 0, 0), blendOf(1, 0)) && !transparent(quad(0, 0, 1, 0, 0), blendOf(0x306, 0)),
            "배경을 지우거나 곱하는 블렌드는 남김");

        std::vector<Quad> quads { quad(0, 0, 1, 9, 9), quad(5, 0, 1, 9, 9), quad(0, 0, 1, 0, 0), quad(-1, 0, 1, 9, 9), quad(0, 0, 0, 9, 9) };
        std::vector<std::uint16_t> in, out(quads.size() * 6);
        for (std::uint16_t i = 0; i < quads.size(); ++i) for (int k : { 0, 1, 2, 3, 2, 1 }) in.push_back(std::uint16_t(i * 4 + k));
        check(collectVisible(quads.data(), in.data(), 0, 5, f, normal, out.data()) == 2, "보이는 쿼드 수");
        check(std::equal(out.begin(), out.begin() + 6, in.begin()) && std::equal(out.begin() + 6, out.begin() + 12, in.begin() + 18), "순서와 인덱스 유지");
        check(collectVisible(quads.data(), in.data(), 3, 2, f, normal, out.data()) == 1 && out[0] == 12, "start부터 세기");
    }

    // 잴 대상이 없는 튜너가 측정을 붙잡고 있으면 다른 튜너가 영원히 기다리게 된다
    {
        AbTuner absent, present;
        int frames = 0;
        for (; frames < 2000 && !present.decided(); ++frames) {
            present.add(present.active() ? 1 : 2);
            absent.endFrame(!present.probing()); // 대상이 없어 add가 불리지 않는다
            present.endFrame(!absent.probing());
        }
        check(present.decided() && present.chosen() && !absent.decided(), "대상이 없는 튜너는 자리를 비켜 줌");
        for (int i = 0; i < 2000 && !absent.decided(); ++i) { // 뒤늦게 대상이 나타나면 다시 잰다
            absent.add(absent.active() ? 1 : 2);
            absent.endFrame(true);
        }
        check(absent.chosen(), "나중에 대상이 나타나면 측정함");
    }

    // 한꺼번에 계산하는 검사가 하나씩 계산하는 검사와 같은 답을 내는가. NaN과 무한대도 섞는다.
    {
        std::mt19937 rng(7);
        auto rnd = [&](float a, float b) { return a + (b - a) * float(rng() % 100001) / 100000.f; };
        float const inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
        std::vector<cull::Quad> quads(200000);
        for (auto& q : quads) {
            float cx = rnd(-3, 3), cy = rnd(-3, 3), size = rng() % 5 ? rnd(0, 1) : 0;
            std::uint8_t color = std::uint8_t(rng() % 3 ? 0 : rng()), alpha = std::uint8_t(rng() % 2 ? 0 : rng());
            for (auto& v : q.v) v = { cx + rnd(-size, size), cy + rnd(-size, size), rnd(-0.1f, 0.1f), color, color, color, alpha, 0, 0 };
            if (rng() % 20 == 0) q.v[rng() % 4].a = 1;
            if (rng() % 50 == 0) (rng() % 2 ? q.v[rng() % 4].x : q.v[rng() % 4].y) = rng() % 2 ? nan : inf;
        }
        float const mvp[16] = { 0.9f, 0.2f, 0, 0.1f, -0.2f, 0.9f, 0, 0.05f, 0, 0, 0, -0.1f, 0.1f, -0.1f, 0, 1 };
        cull::Frustum frustum(mvp);
        for (auto blend : { cull::Blend::Unknown, cull::Blend::AlphaScaled, cull::Blend::Premultiplied }) {
            cull::Invisible invisible(frustum, blend);
            std::size_t different = 0, hidden = 0;
            for (auto const& q : quads) {
                bool slow = cull::collapsed(q) || cull::transparent(q, blend) || frustum.outside(q);
                different += slow != invisible(q);
                hidden += slow;
            }
            check(different == 0 && hidden > quads.size() / 10 && hidden < quads.size(), "SIMD 검사가 하나씩 검사한 것과 같음");
        }
        std::vector<cull::Quad> out(quads.size());
        std::vector<std::uint16_t> indices(quads.size() * 6), picked(quads.size() * 6);
        for (std::size_t i = 0; i < indices.size(); ++i) indices[i] = std::uint16_t(i * 7);
        auto n = cull::collectVisible(quads.data(), quads.size(), frustum, cull::Blend::AlphaScaled, out.data());
        auto m = cull::collectVisible(quads.data(), indices.data(), 0, quads.size(), frustum, cull::Blend::AlphaScaled, picked.data());
        cull::Invisible invisible(frustum, cull::Blend::AlphaScaled);
        std::size_t at = 0;
        bool right = n == m;
        for (std::size_t i = 0; i < quads.size() && right; ++i) {
            if (invisible(quads[i])) continue;
            right = !std::memcmp(&out[at], &quads[i], sizeof(quads[i])) && !std::memcmp(&picked[at * 6], &indices[i * 6], 12);
            ++at;
        }
        check(right && at == n, "보이는 쿼드만 순서대로 모음");

        // 속도: 매번 같은 답을 내는 두 방법을 비교한다
        auto time = [&](auto const& hiddenOf) {
            double best = 1e9;
            std::size_t sum = 0;
            for (int r = 0; r < 15; ++r) {
                auto start = std::chrono::steady_clock::now();
                for (auto const& q : quads) sum += hiddenOf(q);
                best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count());
            }
            return sum ? best / double(quads.size()) : 0;
        };
        double slow = time([&](auto const& q) {
            return cull::collapsed(q) || cull::transparent(q, cull::Blend::AlphaScaled) || frustum.outside(q);
        });
        std::printf("     쿼드 하나 검사(이 컴퓨터): 하나씩 %.1f ns, SIMD %.1f ns\n", slow, time(invisible));
    }

    // 앞서 알리기: 모든 원소를 처리하기 전에 한 번씩만 알리고, 목록 밖은 읽지 않는다
    {
        struct List {
            unsigned num;
            int** arr;
        };
        using Ahead = Lookahead<List>;
        auto run = [](unsigned count, unsigned skipEvery, unsigned newCount) {
            std::vector<int> values(count);
            std::vector<int*> items(count); // 크기를 딱 맞춰 넘겨 읽으면 AddressSanitizer가 찾는다
            for (unsigned i = 0; i < count; ++i) items[i] = &values[i];
            List list { count, items.data() };
            Ahead ahead;
            unsigned at = 0, farthest = 0;
            bool inTime = true;
            auto touch = [&](int* item) {
                ++*item;
                farthest = std::max(farthest, static_cast<unsigned>(item - values.data()) - at);
            };
            ahead.begin(&list, touch);
            for (; at < list.num; ++at) {
                if (at == count / 2) list.num = newCount; // 처리 도중에 줄어든 경우
                if (at >= list.num) break;
                if (skipEvery && at % skipEvery == 0) continue;
                inTime = inTime && values[at] == 1;
                ahead.visit(&values[at], touch);
            }
            bool once = std::ranges::all_of(values, [](int v) { return v <= 1; });
            ahead.end();
            return once && inTime && farthest <= Ahead::kDistance + 1 && !ahead.active();
        };
        bool right = true;
        for (unsigned count : { 0u, 1u, 3u, 7u, 8u, 9u, 40u, 1000u }) {
            for (unsigned skip : { 0u, 2u, 3u, 5u }) right = right && run(count, skip, count) && run(count, skip, count / 2);
        }
        check(right, "처리할 원소를 앞서 한 번씩 알림");

        std::vector<int> values(100);
        std::vector<int*> items;
        for (auto& v : values) items.push_back(&v);
        List list { 100, items.data() };
        Ahead ahead;
        int stranger = 0, told = 0;
        auto touch = [&](int*) { ++told; };
        ahead.begin(&list, touch);
        int first = told;
        ahead.visit(&stranger, touch);
        ahead.visit(items[Ahead::kSearch], touch); // 너무 멀면 다른 목록의 원소로 본다
        check(first == Ahead::kDistance && told == first, "목록에 없는 원소는 무시");
        ahead.visit(items[Ahead::kSearch - 1], touch);
        check(told == first + int(Ahead::kDistance), "건너뛴 원소는 알리지 않고 따라감");
        ahead.visit(items[3], touch);
        check(told == first + int(Ahead::kDistance), "이미 지나간 원소는 무시");
    }
}
