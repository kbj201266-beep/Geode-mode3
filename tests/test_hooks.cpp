// HookDispatch.hpp를 실제 TulipHook과 비교한다. arm64 안드로이드용으로 정적 빌드해 qemu-aarch64-static 으로 돌린다.
// 빌드 방법은 README의 "테스트" 참고.

#include "../src/HookDispatch.hpp"

#include <tulip/TulipHook.hpp>
#include <tulip/platform/AAPCS64Convention.hpp>

#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <thread>

using namespace tulip::hook;
using gro::HookDispatch;

// Geode가 내보내는 함수들. 모드에서도 같은 이름으로 찾는다.
extern "C" void _ZN5tulip4hook7Handler14incrementIndexEPNS0_14HandlerContentE(HookDispatch::Content*);
extern "C" void _ZN5tulip4hook7Handler14decrementIndexEv();

namespace {
    int s_passed = 0, s_failed = 0;
    void check(bool ok, char const* what) {
        ok ? ++s_passed : ++s_failed;
        if (!ok) std::printf("FAILED: %s\n", what);
    }

    // 실행된 순서를 문자로 남긴다
    thread_local std::string t_log;
    void note(char c) { t_log += c; }

    struct Vec { float x, y; };
    struct Rect { float x, y, w, h; };
    struct Big { double v[6]; };

#define PAD asm volatile("nop\nnop\nnop\nnop\nnop\nnop\nnop\nnop\nnop\nnop")

    // 인자와 반환값이 여러 종류인 함수들
    [[gnu::noinline]] int plain(int a, double b) { PAD; note('P'); return a * 3 + static_cast<int>(b * 2); }
    [[gnu::noinline]] Vec vec(Vec a, float b) { PAD; note('V'); return { a.x + b, a.y - b }; }
    [[gnu::noinline]] Rect rect(Rect r, double d) { PAD; note('R'); return { r.y, r.x, r.h, r.w + static_cast<float>(d) }; }
    [[gnu::noinline]] Big big(int n, double d) { PAD; note('B'); Big b; for (int i = 0; i < 6; ++i) b.v[i] = n * i + d; return b; }
    [[gnu::noinline]] long many(long a, long b, long c, long d, long e, long f, long g, long h, long i, long j, double x) {
        PAD; note('M');
        return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i + 10 * j + static_cast<long>(x);
    }
    [[gnu::noinline]] void nothing() { PAD; note('N'); }
    // 서로를 부르고 자기 자신도 부르는 함수들
    [[gnu::noinline]] int even(int n);
    [[gnu::noinline]] int odd(int n);
    int (*volatile s_even)(int) = &even;
    int (*volatile s_odd)(int) = &odd;
    int even(int n) { PAD; note('e'); return n <= 0 ? 0 : 1 + s_odd(n - 1); }
    int odd(int n) { PAD; note('o'); return n <= 0 ? 0 : 1 + s_even(n - 1) + (n % 3 == 0 ? s_odd(n - 2) : 0); }

    [[gnu::noinline]] int deep(int n);
    int (*volatile s_deep)(int) = &deep;
    int deep(int n) { PAD; return n <= 0 ? 0 : 1 + s_deep(n - 1); }

    // 원래 함수를 다시 부르면 다음 훅이 불린다
#define CALL(f) (*const_cast<decltype(&f) volatile*>(&s_##f))
    auto s_plain = &plain; auto s_vec = &vec; auto s_rect = &rect; auto s_big = &big; auto s_many = &many; auto s_nothing = &nothing;
    template <char C> int hookPlain(int a, double b) { note(C); int r = CALL(plain)(a + C, b * 0.5); note(C); return r * 2 + C; }
    template <char C> Vec hookVec(Vec a, float b) { note(C); auto r = CALL(vec)({ a.y, a.x }, b + C); return { r.x * 2, r.y }; }
    template <char C> Rect hookRect(Rect a, double d) { note(C); auto r = CALL(rect)(a, d + C); return { r.x, r.y + 1, r.w, r.h * 2 }; }
    template <char C> Big hookBig(int n, double d) { note(C); auto r = CALL(big)(n + 1, d); r.v[3] += C; return r; }
    template <char C> long hookMany(long a, long b, long c, long d, long e, long f, long g, long h, long i, long j, double x) {
        note(C);
        return CALL(many)(b, a, c, d, e, f, g, h, j, i, x + 1) + C;
    }
    template <char C> void hookNothing() { note(C); CALL(nothing)(); if (C == '2') CALL(plain)(1, 2.0); }
    template <char C> int hookEven(int n) { note(C); return s_even(n) + 1; }
    template <char C> int hookOdd(int n) { note(C); return n > 6 ? s_odd(n) : s_odd(n) + s_even(n - 4); }
    template <char C> int hookDeep(int n) { return s_deep(n) + C; }
    // 원본을 부르지 않는 훅
    int skipPlain(int a, double) { note('x'); return a > 40 ? -1 : CALL(plain)(a, 1.0); }

    template <class R, class... Args>
    HandlerHandle hook(R (*target)(Args...), std::initializer_list<void*> detours) {
        HandlerMetadata meta { createConvention(TulipConvention::Default), AbstractFunction::from<R(Args...)>() };
        auto handler = createHandler(reinterpret_cast<void*>(target), meta).unwrap();
        int priority = 0;
        for (auto d : detours) createHook(handler, d, HookMetadata { .m_priority = priority++ });
        return handler;
    }

    // 훅이 걸린 함수들을 정해진 순서로 부르고 모든 결과를 글로 남긴다
    std::string scenario(unsigned seed) {
        std::mt19937 random(seed);
        t_log.clear();
        std::string out;
        char text[160];
        for (int i = 0; i < 300; ++i) {
            int a = static_cast<int>(random() % 50);
            double b = static_cast<double>(random() % 1000) / 8;
            auto f = static_cast<float>(b);
            switch (random() % 8) {
                case 0: std::snprintf(text, sizeof(text), "%d ", CALL(plain)(a, b)); break;
                case 1: { auto r = CALL(vec)({ f, static_cast<float>(a) }, 1.5f); std::snprintf(text, sizeof(text), "%g,%g ", r.x, r.y); break; }
                case 2: { auto r = CALL(rect)({ f, 2, 3, static_cast<float>(a) }, b); std::snprintf(text, sizeof(text), "%g,%g,%g,%g ", r.x, r.y, r.w, r.h); break; }
                case 3: { auto r = CALL(big)(a, b); std::snprintf(text, sizeof(text), "%g,%g,%g ", r.v[0], r.v[3], r.v[5]); break; }
                case 4: std::snprintf(text, sizeof(text), "%ld ", CALL(many)(a, 2, 3, 4, 5, 6, 7, 8, 9, 10, b)); break;
                case 5: CALL(nothing)(); std::snprintf(text, sizeof(text), "- "); break;
                case 6: std::snprintf(text, sizeof(text), "%d ", s_even(a % 12)); break;
                default: std::snprintf(text, sizeof(text), "%d ", s_odd(a % 12)); break;
            }
            out += text;
        }
        return out + t_log;
    }

    std::uintptr_t address(auto f) { return reinterpret_cast<std::uintptr_t>(f); }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<std::string> plainRuns;
    for (unsigned s = 0; s < 8; ++s) plainRuns.push_back(scenario(s));

    check(!HookDispatch::find(address(&plain)), "no handler before hooking");
    hook(&plain, { (void*)&hookPlain<'1'>, (void*)&skipPlain, (void*)&hookPlain<'3'> });
    hook(&vec, { (void*)&hookVec<'1'> });
    hook(&rect, { (void*)&hookRect<'1'>, (void*)&hookRect<'2'> });
    hook(&big, { (void*)&hookBig<'1'>, (void*)&hookBig<'2'> });
    hook(&many, { (void*)&hookMany<'1'>, (void*)&hookMany<'2'> });
    auto nothingHandle = hook(&nothing, { (void*)&hookNothing<'1'>, (void*)&hookNothing<'2'> });
    hook(&even, { (void*)&hookEven<'1'>, (void*)&hookEven<'2'> });
    hook(&odd, { (void*)&hookOdd<'3'> });
    std::uintptr_t const functions[] = {
        address(&plain), address(&vec), address(&rect), address(&big), address(&many), address(&nothing), address(&even), address(&odd),
    };

    std::vector<std::string> expected;
    for (unsigned s = 0; s < 8; ++s) expected.push_back(scenario(s));
    check(expected != plainRuns, "hooks change the results");

    std::vector<HookDispatch::Handler> handlers;
    for (auto f : functions) {
        auto h = HookDispatch::find(f);
        check(h.has_value(), "handler found");
        if (!h) return 1;
        handlers.push_back(*h);
        check(h->content->end - h->content->begin >= 2, "handler content is a list of functions");
        check(*h->pre == *handlers[0].pre && *h->post == *handlers[0].post, "all handlers share pre and post");
        check(h->end - h->begin >= 176 && h->end - h->begin <= 256, "handler size");
    }

    static HookDispatch dispatch;
    auto increment = &_ZN5tulip4hook7Handler14incrementIndexEPNS0_14HandlerContentE;
    auto decrement = &_ZN5tulip4hook7Handler14decrementIndexEv;
    check(!dispatch.ready(), "not ready before prepare");
    bool prepared = dispatch.prepare(handlers[0], increment, decrement);
    check(prepared, "prepare");
    if (!prepared) return 1;
    check(dispatch.ready() && !dispatch.failed(), "ready after prepare");

    // 아직 아무 처리기도 바꾸지 않았다
    for (unsigned s = 0; s < 8; ++s) check(scenario(s) == expected[s], "same results after prepare");

    // 하나씩 바꾸면서 원래 처리기와 새 처리기가 섞여 있을 때도 결과가 같은지 본다
    for (auto const& h : handlers) {
        check(HookDispatch::install(h), "install");
        check(!HookDispatch::install(h), "install only once");
        auto again = HookDispatch::find(functions[&h - handlers.data()]);
        check(again && again->content == h.content, "still found after install");
        for (unsigned s = 0; s < 8; ++s) check(scenario(s) == expected[s], "same results while partly installed");
    }

    // 깊은 재귀: thread_local 스택의 블록이 늘어나고 줄어드는 경로 (한 블록은 512개)
    {
        hook(&deep, { (void*)&hookDeep<'1'>, (void*)&hookDeep<'2'> });
        int before = s_deep(1300);
        check(before == 1300 + 1301 * ('1' + '2'), "deep recursion with the original handler");
        auto handler = HookDispatch::find(address(&deep));
        check(handler && HookDispatch::install(*handler), "install for the deep function");
        for (int n : { 1300, 0, 255, 256, 511, 512, 513, 1023, 1300, 1 }) {
            check(s_deep(n) == n + (n + 1) * ('1' + '2'), "deep recursion");
        }
    }

    // 다른 스레드는 원래 함수를 쓴다. 게임 스레드와 동시에 돌려 본다.
    {
        std::atomic<bool> same { true };
        std::vector<std::thread> threads;
        for (int t = 0; t < 3; ++t) {
            threads.emplace_back([&] {
                for (int round = 0; round < 6; ++round) {
                    for (unsigned s = 0; s < 8; ++s) same = same && scenario(s) == expected[s];
                }
            });
        }
        for (int round = 0; round < 6; ++round) {
            for (unsigned s = 0; s < 8; ++s) same = same && scenario(s) == expected[s];
        }
        for (auto& t : threads) t.join();
        check(same, "same results with several threads");
    }

    // 훅을 더하고 빼고 순서를 바꿔도 처리기는 그대로 쓰인다
    {
        auto extra = createHook(nothingHandle, (void*)&hookNothing<'9'>, HookMetadata { .m_priority = -5 });
        auto order = [] {
            t_log.clear();
            CALL(nothing)();
            return t_log.substr(0, 3);
        };
        check(order() == "912", "a hook added later runs first");
        updateHookMetadata(nothingHandle, extra, HookMetadata { .m_priority = 50 });
        check(order() == "129", "hook order can change");
        removeHook(nothingHandle, extra);
        check(order() == "12N", "hook removed");
        for (unsigned s = 0; s < 8; ++s) check(scenario(s) == expected[s], "same results after removing a hook");
    }

    // 게임 스레드가 바뀌는 경우: 새 스레드에서 다시 준비하면 그 스레드가 새 함수를 쓴다
    {
        bool ok = false, wasReady = true;
        std::thread([&] {
            wasReady = dispatch.ready();
            ok = dispatch.prepare(handlers[0], increment, decrement) && dispatch.ready();
            for (unsigned s = 0; s < 8; ++s) ok = ok && scenario(s) == expected[s];
        }).join();
        check(!wasReady && ok, "prepare on a new thread");
        check(!dispatch.ready(), "not ready after that thread ended");
        for (unsigned s = 0; s < 8; ++s) check(scenario(s) == expected[s], "same results without a game thread");
        check(dispatch.prepare(handlers[0], increment, decrement), "prepare again");
        for (unsigned s = 0; s < 8; ++s) check(scenario(s) == expected[s], "same results after preparing again");
    }

    // 훅 함수 안에서 준비하는 경우 (게임에서는 항상 어떤 훅 안에서 불린다)
    {
        std::thread([&] {
            static HookDispatch* s_dispatch = &dispatch;
            static HookDispatch::Handler s_handler = handlers[0];
            struct Inside {
                static int run(int n) {
                    note('i');
                    bool ok = s_dispatch->prepare(
                        s_handler, &_ZN5tulip4hook7Handler14incrementIndexEPNS0_14HandlerContentE, &_ZN5tulip4hook7Handler14decrementIndexEv
                    );
                    return s_even(n) + (ok ? 1000 : 0);
                }
            };
            auto handle = hook(&even, {});
            int before = s_even(9);
            auto extra = createHook(handle, (void*)&Inside::run, HookMetadata { .m_priority = -1 });
            check(s_even(0) == 1000 + 2, "prepare inside a hooked function");
            removeHook(handle, extra);
            check(s_even(9) == before, "same results after preparing inside a hook");
        }).join();
    }

    // 모르는 코드는 건드리지 않는다
    alignas(8) static std::uint32_t const odd[64] = { 0x14000004, 0, 0, 0, 0xa9bf7bfd, 0x910003fd, 0xd102c3ff, 0xd503201f };
    check(!HookDispatch::find(address(&odd[0])), "unknown handler is refused");
    static HookDispatch other;
    check(!other.prepare(handlers[0], nullptr, nullptr), "missing functions are refused");

    check(dispatch.prepare(handlers[0], increment, decrement), "prepare on the main thread again");
    auto ns = HookDispatch::measure();
    std::printf("handler pass: %.0f -> %.0f ns (emulated, not comparable with a phone)\n", ns[0], ns[1]);
    std::printf("%d passed, %d failed\n", s_passed, s_failed);
    return s_failed != 0;
}
