#pragma once
// 훅이 걸린 함수를 부를 때마다 드는 비용을 줄인다.
//
// Geode가 쓰는 TulipHook은 훅이 걸린 함수마다 처리기를 만든다. 함수를 한 번 부르면 처리기는 (훅 수 + 1)번 실행되고,
// 그때마다 preHandler로 다음에 실행할 함수를 정하고 postHandler로 정리한다. 안드로이드에서는 이 둘이 thread_local
// 변수를 찾느라 매번 함수를 열 번 넘게 부른다. 오브젝트마다 불리는 함수에 훅이 있으면 이 비용이 게임보다 커진다.
//
// 여기서는 게임 스레드가 쓰는 그 변수들의 위치를 한 번만 찾아 두고, 같은 자료에 같은 일을 하는 함수로 바꾼다.
// 어떤 훅이 어떤 순서로 불리는지는 그대로이고, 다른 스레드는 원래 함수를 쓴다. 구조가 아는 것과 다르거나 원래 함수와
// 결과가 하나라도 다르면 아무것도 바꾸지 않는다.
// 게임/Geode에 의존하지 않는다 (tests/test_hooks.cpp 에서 실제 TulipHook과 비교한다).

#if defined(__linux__) && defined(__aarch64__)

#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace gro {
    class HookDispatch {
    public:
        // tulip::hook::HandlerContent: 우선순위대로 늘어놓은 훅 함수들. 마지막은 원본이다.
        struct Content {
            void** begin;
            void** end;
            void** capacity;
        };
        using Pre = void* (*)(Content*);
        using Post = void (*)();
        using Increment = void (*)(Content*);

        struct Handler {
            std::uintptr_t begin, end; // 처리기 코드가 있는 구간
            Pre* pre;                  // 처리기가 부를 함수의 주소를 적어 둔 자리
            Post* post;
            Content* content;
            std::uint32_t* back;       // 부른 곳으로 돌아가는 명령
        };

        // 훅이 걸린 함수의 첫머리에서 처리기를 찾는다. 아는 모양이 아니면 빈 값.
        static std::optional<Handler> find(std::uintptr_t function) {
            auto at = jumpTarget(function);
            if (!at) return {};
            auto code = reinterpret_cast<std::uint32_t*>(at);
            for (std::size_t i = 0; i < std::size(kHandler); ++i) {
                auto word = code[i];
                if (i == kLoadContent || i == kLoadPre) word &= ~kLiteralOffset;
                if (word != kHandler[i]) return {};
            }
            auto content = literal(at, kLoadContent), pre = literal(at, kLoadPre);
            if (content != pre + 2 * sizeof(void*) || pre % sizeof(void*) || pre <= at || pre - at > 1024) return {};
            auto back = reinterpret_cast<std::uint32_t*>(pre) - 1;
            if (*back == kNop) --back;
            if ((*back != kBranchBack && *back != kReturn) || back[-1] != kLoadFrame) return {};
            return Handler {
                at, content + sizeof(void*), reinterpret_cast<Pre*>(pre), reinterpret_cast<Post*>(pre + sizeof(void*)),
                *reinterpret_cast<Content**>(content), back,
            };
        }

        // 부른 스레드에서 쓸 수 있게 준비한다. 게임 스레드에서 부를 것.
        // handler: 아무 처리기, increment/decrement: Geode가 내보내는 tulip::hook::Handler의 함수들
        bool prepare(Handler const& handler, Increment increment, Post decrement) {
            if (ready()) return true;
            if (m_failed || !increment || !decrement) return false;
            if (!s_pre) { // 스레드가 바뀌어 다시 준비할 때는 이미 알고 있다
                s_pre = *handler.pre;
                s_post = *handler.post;
            }
            State state { thread(), nullptr, nullptr };
            m_failed = !findStacks(increment, decrement, state) || !exitGuard();
            if (m_failed) return false;
            m_states.push_back(new State(state)); // 다른 스레드가 읽고 있을 수 있으므로 해제하지 않는다
            s_state.store(m_states.back(), std::memory_order_release);
            if (sameResults()) return true;
            s_state.store(&s_none, std::memory_order_release);
            m_failed = true;
            return false;
        }

        // 이 스레드에서 쓸 수 있는 상태인지. 게임 스레드가 바뀌면 false가 된다.
        bool ready() const { return s_state.load(std::memory_order_relaxed)->thread == thread(); }
        bool failed() const { return m_failed; }

        // 처리기 하나가 새 함수를 쓰게 한다. 이미 바꿨으면 false.
        // 값 하나를 한 번에 바꾸는 것이라 다른 스레드가 그 처리기를 실행 중이어도 된다.
        static bool install(Handler const& handler) {
            if (*handler.pre != s_pre || *handler.post != s_post) return false;
            // TulipHook은 처리기가 있는 메모리를 항상 쓸 수 있게 둔다. 그렇지 않은 기기라면 건드리지 않는다.
            auto page = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
            auto begin = handler.begin & ~(page - 1);
            auto size = handler.end - begin;
            if (mprotect(reinterpret_cast<void*>(begin), size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return false;
            std::atomic_ref(*handler.pre).store(&pre, std::memory_order_release);
            std::atomic_ref(*handler.post).store(&post, std::memory_order_release);
            // 처리기는 ret이 아닌 br로 돌아가서 CPU가 되돌아갈 곳을 매번 잘못 예측한다. 두 명령이 하는 일은 같다.
            if (*handler.back == kBranchBack) {
                std::atomic_ref(*handler.back).store(kReturn, std::memory_order_release);
                __builtin___clear_cache(reinterpret_cast<char*>(handler.back), reinterpret_cast<char*>(handler.back + 1));
            }
            return true;
        }

        // 처리기를 한 번 거치는 데 드는 시간(ns). [0] 원래 함수, [1] 새 함수
        static std::array<double, 2> measure() {
            return { nanoseconds(s_pre, s_post), nanoseconds(&pre, &post) };
        }

    private:
        // libc++의 std::deque. 원소 512개짜리 블록들의 주소를 배열로 갖고 있다.
        struct Stack {
            static constexpr std::size_t kBlock = 512;
            void* storage;
            void*** begin;
            void*** end;
            void*** capacity;
            std::size_t start, size;

            void*& at(std::size_t i) const { return begin[i / kBlock][i % kBlock]; }
            std::size_t blocks() const { return static_cast<std::size_t>(end - begin); }
        };
        struct State {
            std::uintptr_t thread;
            Stack* contents; // 지금 실행 중인 훅 함수들
            Stack* indices;  // 각각 몇 번째 훅까지 실행했는지
        };

        static std::uintptr_t thread() { return reinterpret_cast<std::uintptr_t>(__builtin_thread_pointer()); }

        // tulip::hook::Handler::incrementIndex + getNextFunction
        static void* pre(Content* content) {
            auto const& s = *s_state.load(std::memory_order_relaxed);
            if (s.thread != thread()) [[unlikely]] return s_pre(content);
            auto& contents = *s.contents;
            auto& indices = *s.indices;
            auto next = contents.start + contents.size, nextIndex = indices.start + indices.size;
            if (contents.size && contents.at(next - 1) == content) {
                auto& index = reinterpret_cast<std::uintptr_t&>(indices.at(nextIndex - 1));
                ++index;
                auto count = static_cast<std::uintptr_t>(content->end - content->begin);
                return content->begin[index < count ? index : index % count];
            }
            // 새 블록이 필요한 드문 경우는 원래 함수에 맡긴다
            if (next + 1 >= contents.blocks() * Stack::kBlock || nextIndex + 1 >= indices.blocks() * Stack::kBlock) [[unlikely]] {
                return s_pre(content);
            }
            contents.at(next) = content;
            ++contents.size;
            indices.at(nextIndex) = nullptr;
            ++indices.size;
            return content->begin[0];
        }

        // tulip::hook::Handler::decrementIndex
        static void post() {
            auto const& s = *s_state.load(std::memory_order_relaxed);
            if (s.thread != thread()) [[unlikely]] return s_post();
            auto& contents = *s.contents;
            auto& indices = *s.indices;
            auto last = contents.start + contents.size - 1, lastIndex = indices.start + indices.size - 1;
            auto& index = reinterpret_cast<std::uintptr_t&>(indices.at(lastIndex));
            if (index) {
                --index;
                return;
            }
            // 원본은 뒤쪽에 빈 블록이 둘 남으면 하나를 해제한다. 그 일은 원래 함수에 맡긴다.
            auto spare = [](Stack const& stack, std::size_t at) { return stack.blocks() * Stack::kBlock - 1 - at; };
            if (spare(contents, last) >= 2 * Stack::kBlock || spare(indices, lastIndex) >= 2 * Stack::kBlock) [[unlikely]] {
                return s_post();
            }
            --contents.size;
            --indices.size;
        }

        // ---- 기계어 읽기 ----

        // TulipHook 3.1.17의 ArmV8Generator::handlerBytes 앞부분
        static constexpr std::uint32_t kHandler[] = {
            0xa9bf7bfd, 0x910003fd, 0xd102c3ff,                         // stp x29, x30 | mov x29, sp | sub sp, #0xb0
            0xa90107e0, 0xa9020fe2, 0xa90317e4, 0xa9041fe6, 0xa90527e8, // stp x0..x9
            0x6d0607e0, 0x6d070fe2, 0x6d0817e4, 0x6d091fe6,             // stp d0..d7
            0x58000000, 0x58000001, 0xd63f0020, 0xaa0003ef,             // ldr x0, =content | ldr x1, =pre | blr x1 | mov x15, x0
            0x6d491fe6, 0x6d4817e4, 0x6d470fe2, 0x6d4607e0,             // ldp d7..d0
            0xa94527e8, 0xa9441fe6, 0xa94317e4, 0xa9420fe2, 0xa94107e0, // ldp x9..x0
        };
        static constexpr std::size_t kLoadContent = 12, kLoadPre = 13;
        static constexpr std::uint32_t kLiteralOffset = 0x00ffffe0;
        static constexpr std::uint32_t kNop = 0xd503201f, kBranchBack = 0xd61f03c0, kReturn = 0xd65f03c0;
        static constexpr std::uint32_t kLoadFrame = 0xa8c17bfd; // ldp x29, x30, [sp], #16

        // word의 [low, low+bits) 비트를 부호 있는 수로
        static constexpr std::int64_t field(std::uint32_t word, unsigned low, unsigned bits) {
            return static_cast<std::int64_t>(static_cast<std::uint64_t>(word) << (64 - low - bits)) >> (64 - bits);
        }
        static std::uintptr_t literal(std::uintptr_t code, std::size_t index) {
            auto at = code + index * 4;
            return at + static_cast<std::uintptr_t>(field(*reinterpret_cast<std::uint32_t const*>(at), 5, 19) * 4);
        }
        // adrp와 adr가 가리키는 주소
        static std::uintptr_t pageAddress(std::uintptr_t at, std::uint32_t word) {
            auto offset = field(word, 5, 19) * 4 + static_cast<std::int64_t>(word >> 29 & 3);
            bool page = word >> 31;
            return page ? (at & ~std::uintptr_t { 0xfff }) + static_cast<std::uintptr_t>(offset * 4096)
                        : at + static_cast<std::uintptr_t>(offset);
        }

        // 함수 첫머리의 점프가 가리키는 곳. TulipHook은 거리에 따라 세 가지 중 하나를 쓴다.
        static std::uintptr_t jumpTarget(std::uintptr_t function) {
            auto code = reinterpret_cast<std::uint32_t const*>(function);
            constexpr std::uint32_t kBranchX16 = 0xd61f0200;
            if (code[0] >> 26 == 0b000101) return function + static_cast<std::uintptr_t>(field(code[0], 0, 26) * 4); // b
            if (code[0] == 0x58000050 && code[1] == kBranchX16) { // ldr x16, #8 | br x16
                std::uintptr_t target;
                std::memcpy(&target, code + 2, sizeof(target));
                return target;
            }
            if ((code[0] & 0x9f00001f) == 0x90000010 && (code[1] & 0xffc003ff) == 0x91000210 && code[2] == kBranchX16) {
                return pageAddress(function, code[0]) + (code[1] >> 10 & 0xfff); // adrp x16 | add x16 | br x16
            }
            return 0;
        }

        // ---- thread_local 변수 찾기 ----

        // 안드로이드의 thread_local은 { 크기, 정렬, ... }을 적은 표의 주소를 __emutls_get_address에 넘겨 찾는다.
        // incrementIndex가 어떤 표를 넘기는지 코드에서 읽는다.
        static std::vector<Stack*> findCandidates(std::uintptr_t increment) {
            using Lookup = void* (*)(void*);
            std::vector<Stack*> out;
            std::uintptr_t page = 0, control = 0, lookup = 0;
            for (std::size_t i = 0; i < 256; ++i) {
                auto at = increment + i * 4;
                auto word = *reinterpret_cast<std::uint32_t const*>(at);
                if ((word & 0x9f00001f) == 0x90000000) page = pageAddress(at, word), control = 0;             // adrp x0
                else if ((word & 0x9f00001f) == 0x10000000) control = pageAddress(at, word);                  // adr x0
                else if ((word & 0xffc003ff) == 0x91000000 && page) control = page + (word >> 10 & 0xfff);    // add x0, x0
                else if (word >> 26 == 0b100101) {                                                            // bl
                    auto target = at + static_cast<std::uintptr_t>(field(word, 0, 26) * 4);
                    if (!lookup && control) lookup = target; // 첫 호출은 초기화 여부를 담은 변수를 찾는다
                    if (control && target == lookup && control % 8 == 0) {
                        auto size = *reinterpret_cast<std::uintptr_t const*>(control);
                        if (size == sizeof(Stack)) {
                            auto found = static_cast<Stack*>(reinterpret_cast<Lookup>(lookup)(reinterpret_cast<void*>(control)));
                            if (found && std::ranges::find(out, found) == out.end()) out.push_back(found);
                        }
                    }
                    page = control = 0;
                }
                else if (word == kReturn && out.size() >= 2) break;
            }
            return out;
        }

        // 원래 함수를 한 번 불러 보고 어느 변수가 어떻게 바뀌는지로 구분한다
        static bool findStacks(Increment increment, Post decrement, State& state) {
            auto candidates = findCandidates(reinterpret_cast<std::uintptr_t>(increment));
            std::vector<std::size_t> sizes;
            for (auto stack : candidates) sizes.push_back(stack->size);
            Content probe {};
            increment(&probe);
            for (std::size_t i = 0; i < candidates.size(); ++i) {
                auto const& stack = *candidates[i];
                auto last = stack.start + stack.size - 1;
                if (stack.size != sizes[i] + 1 || !stack.begin || stack.end <= stack.begin || stack.capacity < stack.end) continue;
                if (stack.start >= 2 * Stack::kBlock || stack.blocks() > 1 << 16 || last / Stack::kBlock >= stack.blocks()) continue;
                auto top = stack.at(last);
                if (top == &probe) state.contents = candidates[i];
                else if (!top) state.indices = candidates[i];
            }
            decrement();
            for (std::size_t i = 0; i < candidates.size(); ++i) {
                if (candidates[i]->size != sizes[i]) return false;
            }
            return state.contents && state.indices;
        }

        // 여러 함수가 서로를 부르는 상황을 만들어 원래 함수와 새 함수가 매번 같은 답을 주는지 본다
        static bool sameResults() {
            std::array<std::array<void*, 4>, 3> functions;
            std::array<Content, 3> contents;
            for (std::size_t i = 0; i < contents.size(); ++i) {
                for (auto& f : functions[i]) f = &f;
                contents[i] = { functions[i].data(), functions[i].data() + 2 + i, functions[i].data() + 4 };
            }
            auto run = [&](Pre enter, Post leave) {
                std::vector<void*> log;
                auto const& s = *s_state.load(std::memory_order_relaxed);
                std::uint32_t random = 12345;
                int depth = 0;
                for (int i = 0; i < 4000 || depth; ++i) {
                    random = random * 1664525 + 1013904223;
                    auto choice = random >> 16;
                    if (depth && (i >= 4000 || choice % 16 < 7)) leave(), --depth;
                    else log.push_back(enter(&contents[choice / 16 % 8 < 5 ? 0 : choice / 128 % 3])), ++depth;
                    log.push_back(reinterpret_cast<void*>(s.contents->size));
                    log.push_back(reinterpret_cast<void*>(s.indices->size));
                }
                return log;
            };
            auto expected = run(s_pre, s_post);
            return expected == run(&pre, &post) && expected == run(s_pre, &post) && expected == run(&pre, s_post);
        }

        // 스레드가 끝나면 thread_local 변수도 해제되므로 더 쓰지 않는다
        static bool exitGuard() {
            static pthread_key_t key;
            static bool const created = pthread_key_create(&key, [](void*) {
                if (s_state.load(std::memory_order_relaxed)->thread == thread()) s_state.store(&s_none, std::memory_order_release);
            }) == 0;
            return created && pthread_setspecific(key, &key) == 0;
        }

        static double nanoseconds(Pre enter, Post leave) {
            void* function = nullptr;
            Content content { &function, &function + 1, &function + 1 };
            double best = 1e9;
            for (int round = 0; round < 5; ++round) {
                constexpr int kCalls = 2000;
                auto start = std::chrono::steady_clock::now();
                for (int i = 0; i < kCalls; ++i) {
                    enter(&content);
                    leave();
                }
                best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / kCalls);
            }
            return best;
        }

        static inline State const s_none {};
        static inline std::atomic<State const*> s_state { &s_none };
        static inline Pre s_pre = nullptr;
        static inline Post s_post = nullptr;

        std::vector<State const*> m_states;
        bool m_failed = false;
    };
}

#endif
