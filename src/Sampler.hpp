#pragma once
// 스레드가 지금 어떤 코드를 실행 중인지 일정한 간격으로 기록한다 (표본 추출 프로파일러).
// 함수에 타이머를 심는 방식과 달리 모르는 함수까지 모두 재고, 게임을 거의 느리게 하지 않는다.
// 스레드가 CPU를 쓰는 동안에만 표본이 생기므로 GPU나 화면을 기다리는 시간은 들어가지 않는다.
// 게임/Geode에 의존하지 않는다 (tests/test_profile.cpp 로 검증).

#if defined(__linux__) // 안드로이드 포함

#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#ifndef sigev_notify_thread_id
    #define sigev_notify_thread_id _sigev_un._tid
#endif

namespace gro {
    class Sampler {
    public:
        static constexpr std::size_t kMaxFrames = 96;

        // 부른 스레드를 재기 시작한다. 이미 재고 있으면 그대로 둔다.
        bool start() {
            if (m_running && m_tid == gettid()) return true;
            stop();
            if (!installHandler() || !findStack()) return false;
            if (!m_buffer) m_buffer = std::make_unique<std::uintptr_t[]>(kBufferSize);
            m_thread = pthread_self();
            m_tid = gettid();
            s_active.store(this, std::memory_order_release);

            sigevent event {};
            event.sigev_notify = SIGEV_THREAD_ID;
            event.sigev_signo = SIGPROF;
            event.sigev_notify_thread_id = m_tid;
            // CPU 시간 타이머는 커널 틱(보통 4ms)마다 확인되므로 간격을 짧게 줘도 초당 250개쯤 모인다
            if (timer_create(CLOCK_THREAD_CPUTIME_ID, &event, &m_timer) != 0) return false;
            itimerspec spec {};
            spec.it_value.tv_nsec = spec.it_interval.tv_nsec = 1'000'000;
            m_running = timer_settime(m_timer, 0, &spec, nullptr) == 0;
            if (!m_running) timer_delete(m_timer);
            return m_running;
        }

        // 버퍼는 남겨 둔다. 이미 보내진 신호가 늦게 도착할 수 있다.
        void stop() {
            if (!m_running) return;
            m_running = false;
            s_active.store(nullptr, std::memory_order_release);
            timer_delete(m_timer);
        }

        bool running() const { return m_running; }

        // 레벨 안에서만 모으려고 켜고 끈다
        void setRecording(bool on) { m_recording.store(on, std::memory_order_relaxed); }

        // 모인 표본을 꺼낸다. start를 부른 스레드에서 부를 것.
        // each(frames, cpu): [0] 실행 중이던 주소, [1] 링크 레지스터(없으면 0), [2..] 바깥으로 가며 되돌아갈 주소들
        template <class Fn>
        void drain(Fn&& each) {
            std::uintptr_t frames[kMaxFrames];
            auto tail = m_tail.load(std::memory_order_relaxed);
            while (tail != m_head.load(std::memory_order_acquire)) {
                auto header = m_buffer[tail++ & kMask];
                std::size_t n = header & 0xff;
                for (std::size_t i = 0; i < n; ++i) frames[i] = m_buffer[tail++ & kMask];
                m_tail.store(tail, std::memory_order_release);
                each(std::span<std::uintptr_t const>(frames, n), static_cast<int>(header >> 8));
            }
        }

        // 버퍼가 가득 차서 버린 수
        std::uint64_t dropped() const { return m_dropped.load(std::memory_order_relaxed); }

    private:
        static constexpr std::size_t kBufferSize = 1 << 17;
        static constexpr std::size_t kMask = kBufferSize - 1;

        struct Registers {
            std::uintptr_t pc, lr, fp, sp;
        };
        static Registers registers(ucontext_t const& c) {
            auto const& m = c.uc_mcontext;
#if defined(__aarch64__)
            return { m.pc, m.regs[30], m.regs[29], m.sp };
#elif defined(__arm__)
            // Thumb 코드에는 믿을 만한 프레임 사슬이 없어 바로 위 호출자까지만 안다
            return { m.arm_pc, m.arm_lr, 0, m.arm_sp };
#elif defined(__x86_64__)
            return {
                static_cast<std::uintptr_t>(m.gregs[REG_RIP]), 0, static_cast<std::uintptr_t>(m.gregs[REG_RBP]),
                static_cast<std::uintptr_t>(m.gregs[REG_RSP]),
            };
#else
            (void)m;
            return {};
#endif
        }

        // 되돌아갈 주소에 서명(PAC)이 붙어 있으면 떼어 낸다. 사용자 주소는 48비트를 넘지 않는다.
        static std::uintptr_t strip(std::uintptr_t address) {
            if constexpr (sizeof(address) == 8) return address & 0xffff'ffff'ffff;
            else return address;
        }

        static bool installHandler() {
            // 한 번 설치하면 되돌리지 않는다. SIGPROF의 기본 동작은 프로세스 종료라서 늦게 온 신호가 게임을 끌 수 있다.
            static bool const installed = [] {
                struct sigaction action {};
                action.sa_sigaction = &onSignal;
                action.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
                sigemptyset(&action.sa_mask);
                return sigaction(SIGPROF, &action, nullptr) == 0;
            }();
            return installed;
        }

        bool findStack() {
            pthread_attr_t attr;
            if (pthread_getattr_np(pthread_self(), &attr) != 0) return false;
            void* low = nullptr;
            std::size_t size = 0;
            bool ok = pthread_attr_getstack(&attr, &low, &size) == 0 && low && size;
            pthread_attr_destroy(&attr);
            m_stackBegin = reinterpret_cast<std::uintptr_t>(low);
            m_stackEnd = m_stackBegin + size;
            return ok;
        }

        // 신호 처리기 안에서 돈다. 메모리 할당이나 잠금을 쓰면 안 된다.
        static void onSignal(int, siginfo_t*, void* context) {
            auto self = s_active.load(std::memory_order_acquire);
            if (!self || !self->m_recording.load(std::memory_order_relaxed)) return;
            if (!pthread_equal(self->m_thread, pthread_self())) return;
            int savedErrno = errno;
            self->record(registers(*static_cast<ucontext_t const*>(context)));
            errno = savedErrno;
        }

        void record(Registers r) {
            std::uintptr_t frames[kMaxFrames];
            std::size_t n = 0;
            frames[n++] = r.pc;
            frames[n++] = strip(r.lr);
            // 프레임 사슬: [이전 프레임 주소, 되돌아갈 주소]. 이 스레드가 쓰고 있는 스택 안에서만 읽는다.
            auto fp = r.sp >= m_stackBegin && r.sp < m_stackEnd ? r.fp : 0;
            while (n < kMaxFrames && fp >= r.sp && fp % sizeof(fp) == 0 && fp + 2 * sizeof(fp) <= m_stackEnd) {
                auto link = reinterpret_cast<std::uintptr_t const*>(fp);
                auto back = strip(link[1]);
                if (!back) break;
                frames[n++] = back;
                if (link[0] <= fp) break; // 호출자의 프레임은 항상 더 높은 주소에 있다
                fp = link[0];
            }

            auto head = m_head.load(std::memory_order_relaxed);
            if (kBufferSize - (head - m_tail.load(std::memory_order_acquire)) < n + 1) {
                m_dropped.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            auto cpu = static_cast<std::uintptr_t>(sched_getcpu() & 0xffff);
            m_buffer[head++ & kMask] = cpu << 8 | n;
            for (std::size_t i = 0; i < n; ++i) m_buffer[head++ & kMask] = frames[i];
            m_head.store(head, std::memory_order_release);
        }

        static inline std::atomic<Sampler*> s_active { nullptr };

        std::unique_ptr<std::uintptr_t[]> m_buffer;
        std::atomic<std::size_t> m_head { 0 }, m_tail { 0 };
        std::atomic<std::uint64_t> m_dropped { 0 };
        std::atomic<bool> m_recording { false };
        pthread_t m_thread {};
        pid_t m_tid = 0;
        std::uintptr_t m_stackBegin = 0, m_stackEnd = 0;
        timer_t m_timer {};
        bool m_running = false;
    };
}

#endif
