// 프로파일러(표본 추출, 심볼 찾기, 코드 적기) 시험. 리눅스에서만 돈다.
// g++ -std=c++23 -O2 -fno-omit-frame-pointer -rdynamic tests/test_profile.cpp -pthread -o test_profile && ./test_profile

#include "../src/CodeDump.hpp"
#include "../src/CpuProfile.hpp"
#include "../src/Sampler.hpp"

#include <sys/mman.h>
#include <cmath>
#include <cstdio>
#include <thread>

using namespace gro;

static int s_failed = 0, s_passed = 0;
static void check(bool ok, char const* what) {
    ok ? ++s_passed : ++s_failed;
    if (!ok) std::printf("FAIL %s\n", what);
}

#define EXPORT extern "C" __attribute__((noinline, visibility("default")))

static volatile double s_sink = 0;

// 다른 함수를 부르지 않는 함수. 호출자를 스택에 저장하지 않을 수 있다.
EXPORT double leafWork(int n) {
#ifdef __x86_64__ // 링크 레지스터가 없는 x86에서는 프레임을 만들게 한다
    [[maybe_unused]] int volatile keepsFrame = n;
#endif
    double x = 1;
    for (int i = 0; i < n; ++i) x = x * 1.0000001 + 0.5;
    return x;
}
EXPORT void heavyPart() {
    s_sink = s_sink + leafWork(60000);
    s_sink = s_sink + 1;
}
EXPORT void lightPart() {
    s_sink = s_sink + leafWork(20000);
    s_sink = s_sink + 1;
}
EXPORT void recursive(int depth) {
    if (depth) recursive(depth - 1);
    else heavyPart();
    s_sink = s_sink + 1;
}
EXPORT void gameLoop() {
    recursive(5);
    lightPart();
    s_sink = s_sink + 1;
}
static void runFor(double cpuSeconds, void (*work)()) {
    auto now = [] {
        timespec t;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return static_cast<double>(t.tv_sec) + 1e-9 * static_cast<double>(t.tv_nsec);
    };
    for (double end = now() + cpuSeconds; now() < end;) work();
}

extern "C" {
    __attribute__((visibility("default"))) int volatile gameNumbers[8] = { 5, 6, 7 };
}
EXPORT int readsVariable(int i) { return gameNumbers[i]; }

struct Base {
    virtual ~Base() = default;
    virtual int alpha() { return 1; }
    virtual int beta() { return 2; }
};
struct __attribute__((visibility("default"))) Derived : Base {
    __attribute__((noinline)) int beta() override;
};
int Derived::beta() { return 3; }

template <class F>
static std::uintptr_t addressOf(F* f) { return Symbols::codeAddress(reinterpret_cast<std::uintptr_t>(f)); }

static void testNames() {
    auto shorten = [](char const* s) { return Symbols::shorten(s); };
    check(shorten("GJBaseGameLayer::moveObjects(cocos2d::CCArray*, double, double, bool)") == "GJBaseGameLayer::moveObjects", "method");
    check(shorten("cocos2d::CCNode::visit()") == "CCNode::visit", "cocos prefix");
    check(shorten("void std::__ndk1::vector<int, std::__ndk1::allocator<int> >::push_back<int>(int&&)") == "std::vector::push_back", "template");
    check(shorten("(anonymous namespace)::foo(int)") == "anon::foo", "anonymous");
    check(shorten("cocos2d::CCPoint::operator<(cocos2d::CCPoint const&)") == "CCPoint::operator<", "operator<");
    check(shorten("Foo::operator()(int)") == "Foo::operator()", "operator()");
    check(shorten("operator new(unsigned long)") == "operator new", "operator new");
    check(shorten("glDrawElements") == "glDrawElements", "plain");
    check(shorten("non-virtual thunk to PlayLayer::foo()") == "non-virtual thunk to PlayLayer::foo", "thunk");
}

static void testSymbols() {
    Symbols symbols(addressOf(&leafWork));
    check(symbols.mainModule() >= 0, "main module");
    int f = symbols.find(addressOf(&heavyPart));
    check(symbols.inMainModule(f) && symbols.name(f) == "heavyPart", "own function");
    check(symbols.find(addressOf(&heavyPart) + 4) == f, "same function, other address");
    check(symbols.find(addressOf(&lightPart)) != f, "different function");
    check(symbols.function(f).begin == addressOf(&heavyPart), "begin");
    check(symbols.find(0x10) == 0 && symbols.find(reinterpret_cast<std::uintptr_t>(&symbols)) == 0, "not code");
    int libc = symbols.find(addressOf(&std::fopen));
    check(libc && !symbols.inMainModule(libc) && symbols.name(libc).find("fopen") != std::string::npos, "libc function");

    auto table = symbols.variable("_ZTV7Derived");
    check(table.end - table.begin >= 6 * sizeof(void*), "vtable");
    check(symbols.variable("no_such_symbol").begin == 0, "missing variable");
    auto nameAt = [&](std::uintptr_t address) { return std::string_view(symbols.variableAt(address) ? symbols.variableAt(address) : ""); };
    auto numbers = reinterpret_cast<std::uintptr_t>(gameNumbers);
    check(nameAt(numbers) == "gameNumbers" && nameAt(numbers + sizeof(gameNumbers) - 1) == "gameNumbers", "variable at address");
    check(nameAt(numbers - 1) != "gameNumbers" && nameAt(numbers + sizeof(gameNumbers)) != "gameNumbers", "variable bounds");
    check(nameAt(16).empty() && nameAt(addressOf(&heavyPart)).empty(), "not a variable");
    check(symbols.readable(symbols.mainModule(), table.begin, 8) && !symbols.readable(symbols.mainModule(), 16, 1), "readable");

    // 훅이 만드는 것 같은 이름 없는 실행 메모리
    void* page = mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page != MAP_FAILED) {
        Symbols later(addressOf(&leafWork));
        int hook = later.find(reinterpret_cast<std::uintptr_t>(page) + 64);
        check(hook && later.name(hook) == "(hook code)", "generated code");
        munmap(page, 4096);
    }
}

static void testSampling() {
    static Sampler sampler; // 늦게 온 신호가 접근할 수 있으므로 해제하지 않는다
    CpuProfile profile(addressOf(&leafWork));
    auto collect = [&] {
        sampler.drain([&](auto frames, int cpu) { profile.add(frames, cpu); });
    };
    auto share = [&](std::vector<CpuProfile::Row> const& rows, char const* name) {
        for (auto r : rows) if (profile.symbols().name(r.function) == name) return profile.percent(r.count);
        return 0.0;
    };

    check(sampler.start() && sampler.running(), "start");
    runFor(0.1, gameLoop);
    collect();
    check(profile.samples() == 0, "nothing while not recording");

    sampler.setRecording(true);
    runFor(1.5, gameLoop);
    std::thread([] { runFor(0.3, lightPart); }).join(); // 다른 스레드는 재지 않는다
    sampler.setRecording(false);
    collect();
    std::printf("samples %zu, dropped %zu\n", static_cast<std::size_t>(profile.samples()), static_cast<std::size_t>(sampler.dropped()));
    std::fputs(profile.tree(1).c_str(), stdout);
    check(profile.samples() > 100, "enough samples");

    auto self = profile.bySelf();
    auto total = profile.byTotal();
    check(share(self, "leafWork") > 90, "leaf has the time");
#ifndef __arm__ // 32비트 ARM은 호출자를 하나까지만 안다
    check(std::abs(share(total, "heavyPart") - 75) < 8, "heavy part 75%");
    check(std::abs(share(total, "lightPart") - 25) < 8, "light part 25%");
    check(share(total, "gameLoop") > 97, "loop");
    check(std::abs(share(total, "recursive") - share(total, "heavyPart")) < 2, "recursion counted once");
    auto tree = profile.tree(1);
    check(tree.find("gameLoop\n") < tree.find("recursive\n") && tree.find("recursive\n") < tree.find("heavyPart\n")
        && tree.find("heavyPart\n") < tree.find("leafWork\n"), "tree order");
#endif
    std::uint32_t leaves = 0;
    for (auto [pc, n] : profile.leaves()) {
        leaves += n;
        check(profile.symbols().inMainModule(profile.symbols().find(pc)), "leaf in module");
    }
    check(leaves > profile.samples() * 9 / 10, "leaf addresses");

    // 게임으로 돌아올 때처럼 스레드가 바뀌어도 이어서 잰다
    profile.clear();
    check(profile.samples() == 0, "clear");
    std::thread([&] {
        check(sampler.start(), "restart on another thread");
        sampler.setRecording(true);
        runFor(0.4, gameLoop);
        sampler.setRecording(false);
        collect();
        sampler.stop();
    }).join();
    check(profile.samples() > 25 && share(profile.bySelf(), "leafWork") > 90, "samples from another thread");
    check(!sampler.running(), "stopped");
    raise(SIGPROF); // 멈춘 뒤에 온 신호가 프로세스를 끝내면 안 된다

    // 한참 꺼내지 않으면 버리되 망가지지 않는다
    std::uint64_t before = sampler.dropped();
    check(sampler.start(), "start again");
    sampler.setRecording(true);
    for (int i = 0; i < 60000; ++i) raise(SIGPROF);
    sampler.setRecording(false);
    sampler.stop();
    profile.clear();
    collect();
    check(sampler.dropped() > before && profile.samples() > 1000, "full buffer");
}

// 훅 때문에 쓴 시간만 그 함수에 매긴다. 호출자 쪽 주소는 호출 명령 다음을 가리킨다.
static void testHookShare() {
    CpuProfile profile(addressOf(&leafWork));
    std::uintptr_t const handlerA = 0x1000, handlerB = 0x2000; // 어떤 라이브러리에도 속하지 않는 주소
    profile.setHooks({ { handlerB, handlerB + 0x100, "B" }, { handlerA, handlerA + 0x100, "A" } });
    std::uintptr_t const game = addressOf(&gameLoop) + 4, mod = addressOf(&std::fopen) + 4;
    auto add = [&](std::vector<std::uintptr_t> frames) { profile.add(frames, 0); };
    auto counts = [&] {
        std::string out;
        for (auto const& h : profile.byHook()) out += h.name + std::to_string(h.count) + " ";
        return out + std::to_string(profile.hookSamples());
    };

    add({ mod, game, game });           // 훅과 상관없는 라이브러리
    add({ game, mod, handlerA + 8, game }); // 모드가 부른 게임 함수는 게임의 시간이다
    add({ handlerA + 0x100, game, game }); // 처리기 바로 다음 주소
    check(counts() == "0", "time without hooks");

    add({ handlerA + 4, game, game });           // 처리기 자신
    add({ mod, 0, handlerA + 0x100, game });     // 처리기의 마지막 명령이 부른 모드 코드
    add({ mod, mod, mod, handlerB + 8, game });  // 모드 코드 여러 단계
    add({ mod, mod, handlerB + 8, mod, handlerA + 8, game }); // 겹쳐 있으면 안쪽 것
    add({ mod, handlerB, game, handlerB + 8, game }); // 처리기로 돌아가는 주소가 아님
    add({ handlerB + 0xfc, 0, game });
    check(counts() == "B3 A2 5", "time of hooks");
    check(profile.samples() == 9, "all samples counted");
    profile.clear();
    check(counts() == "0", "hook times cleared");
    add({ handlerA, game, game });
    check(counts() == "A1 1", "hooks kept after clearing");
    profile.setHooks({});
    add({ handlerA, game, game });
    check(counts() == "0", "hooks removed");
}

// clang이 만든 코드. 주소 0x10000에 있다고 보고 읽는다.
static void testReferences() {
    std::uint32_t const code[] = {
        0xd0000008, // adrp x8, 0x12000
        0xbd401100, // ldr s0, [x8, #0x10]
        0xf0ffffe9, // adrp x9, 0xf000
        0xf9400929, // ldr x9, [x9, #0x10]
        0x91008108, // add x8, x8, #0x20
        0x3dc00501, // ldr q1, [x8, #0x10]
        0xf9400108, // ldr x8, [x8]
        0xb9400500, // ldr w0, [x8, #4]   x8은 이제 모르는 값
        0x940003f8, // bl 0x11000
        0x17fffc00, // b 0xf024
        0x54000040, // b.eq (함수 안)
        0x17ffffff, // b (함수 안)
    };
    auto refs = findReferences({ reinterpret_cast<std::uint8_t const*>(code), sizeof(code) }, 0x10000);
    struct { std::uint32_t at; std::uintptr_t target; std::uint32_t size; } const want[] = {
        { 0x04, 0x12010, 4 }, { 0x0c, 0xf010, 8 }, { 0x10, 0x12020, 64 }, { 0x14, 0x12030, 16 }, { 0x18, 0x12020, 8 },
        { 0x20, 0x11000, 0 }, { 0x24, 0xf024, 0 },
    };
    check(refs.size() == std::size(want), "reference count");
    for (std::size_t i = 0; i < std::min(refs.size(), std::size(want)); ++i) {
        bool same = refs[i].at == want[i].at && refs[i].target == want[i].target && refs[i].size == want[i].size;
        check(same, "reference");
        if (!same) std::printf("  %x -> %zx (%u)\n", refs[i].at, static_cast<std::size_t>(refs[i].target), refs[i].size);
    }
}

static void testDump() {
    Symbols symbols(addressOf(&leafWork));
    CodeDump dump(symbols);
    std::vector<int> calls;
    int f = symbols.find(addressOf(&heavyPart));
    auto text = dump.describe(f, calls);
    check(text.starts_with("fn ") && text.find(" patched 0 heavyPart\ncode ") != std::string::npos, "header");
#ifdef __aarch64__
    std::fputs(text.c_str(), stdout);
    check(std::ranges::find(calls, symbols.find(addressOf(&leafWork))) != calls.end(), "called function");
    check(text.find(" leafWork\n") != std::string::npos, "called name");
    check(dump.describe(symbols.find(addressOf(&readsVariable)), calls).find("gameNumbers\n") != std::string::npos, "variable name");
#endif

    // 코드를 되돌려 메모리와 비교한다
    auto begin = text.find("code ") + 5;
    auto encoded = text.substr(begin, text.find('\n', begin) - begin);
    std::vector<std::uint8_t> bytes;
    std::uint32_t v = 0;
    int bits = 0;
    for (char c : encoded) {
        if (c == '=') break;
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : 63;
        v = v << 6 | static_cast<std::uint32_t>(d);
        if ((bits += 6) >= 8) bytes.push_back(static_cast<std::uint8_t>(v >> (bits -= 8)));
    }
    auto const& range = symbols.function(f);
    check(bytes.size() == range.end - range.begin
        && !std::memcmp(bytes.data(), reinterpret_cast<void const*>(range.begin), bytes.size()), "code bytes");

    // 메모리에서 앞부분이 바뀐 함수도 원래 코드를 읽는다
    auto page = range.begin & ~std::uintptr_t { 4095 };
    if (mprotect(reinterpret_cast<void*>(page), 8192, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        std::uint8_t saved[4];
        std::memcpy(saved, reinterpret_cast<void*>(range.begin), 4);
        std::memset(reinterpret_cast<void*>(range.begin), 0xee, 4);
        CodeDump second(symbols);
        std::vector<int> ignored;
        auto again = second.describe(f, ignored);
        std::memcpy(reinterpret_cast<void*>(range.begin), saved, 4);
        mprotect(reinterpret_cast<void*>(page), 8192, PROT_READ | PROT_EXEC);
        __builtin___clear_cache(reinterpret_cast<char*>(range.begin), reinterpret_cast<char*>(range.begin) + 4);
        check(again.find(" patched 4 ") != std::string::npos && again.find(encoded) != std::string::npos, "original code of a hooked function");
    }

    // 훅이 걸린 쪽은 권한이 잠시 달라져 매핑이 둘로 갈라질 수 있다. 그 경계에 걸친 코드도 읽는다.
    auto border = (addressOf(&leafWork) & ~std::uintptr_t { 4095 }) + 4096;
    std::vector<std::uint8_t> around(reinterpret_cast<std::uint8_t*>(border - 40), reinterpret_cast<std::uint8_t*>(border + 40));
    if (mprotect(reinterpret_cast<void*>(border), 4096, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        check(OriginalCode().read(border - 40, 80) == around, "code across two mappings");
        mprotect(reinterpret_cast<void*>(border), 4096, PROT_READ | PROT_EXEC);
    }
    check(OriginalCode().read(16, 4).empty(), "unmapped code");

    auto table = dump.vtable("_ZTV7Derived");
    check(table.find("_ZN7Derived4betaEv") != std::string::npos, "virtual function table");
    check(dump.vtable("_ZTV7Nothing").empty(), "missing table");
}

int main() {
    Derived d;
    s_sink = d.beta();
    testNames();
    testSymbols();
    testSampling();
    testHookShare();
    testReferences();
    testDump();
    std::printf("%d passed, %d failed\n", s_passed, s_failed);
    return s_failed != 0;
}
