#pragma once
// 안드로이드 전용: 스레드를 빠른 코어에 두고, 프레임에 걸린 시간을 시스템에 알린다.
// 게임이 하는 일은 바꾸지 않는다. 실패하면 아무 일도 하지 않는다.

#include <Geode/platform/cplatform.h>

#ifdef GEODE_IS_ANDROID

#include <dlfcn.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace gro::android {
    // 파일의 첫 줄. 읽을 수 없으면 비어 있다.
    inline std::string readLine(std::string const& path) {
        char text[256] = "";
        if (auto file = std::fopen(path.c_str(), "re")) {
            if (!std::fgets(text, sizeof(text), file)) text[0] = 0;
            std::fclose(file);
        }
        std::string out = text;
        if (out.ends_with('\n')) out.pop_back();
        return out;
    }

    // 코어 정보. 예: coreInfo(7, "cpufreq/scaling_cur_freq")
    inline std::string coreInfo(int core, std::string const& name) {
        return readLine("/sys/devices/system/cpu/cpu" + std::to_string(core) + "/" + name);
    }
    inline long coreNumber(int core, std::string const& name) { return std::atol(coreInfo(core, name).c_str()); }

    struct Core {
        int id;
        long maxKhz;
    };
    inline std::vector<Core> const& cores() {
        static auto const list = [] {
            std::vector<Core> out;
            for (int i = 0; i < CPU_SETSIZE && i < 32; ++i) {
                if (long khz = coreNumber(i, "cpufreq/cpuinfo_max_freq"); khz > 0) out.push_back({ i, khz });
            }
            return out;
        }();
        return list;
    }

    // 가장 느린 코어 묶음을 뺀 나머지. 모두 같은 속도이거나 읽을 수 없으면 비어 있다.
    inline std::vector<int> const& fastCores() {
        static auto const fast = [] {
            std::vector<int> out;
            auto const& all = cores();
            if (all.empty()) return out;
            long slowest = std::ranges::min(all, {}, &Core::maxKhz).maxKhz;
            for (auto [id, khz] : all) {
                if (khz > slowest) out.push_back(id);
            }
            return out;
        }();
        return fast;
    }

    // 지금 스레드를 화면 그리기용 우선순위로 올리고 느린 코어로 밀려나지 않게 한다
    inline void preferFastCores() {
        // android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY. 앱이 자기 스레드에 쓸 수 있는 값이다.
        setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), -8);
        auto const& cores = fastCores();
        if (cores.size() < 2) return; // 빠른 코어가 하나뿐이면 다른 스레드와 다투게 된다
        cpu_set_t set;
        CPU_ZERO(&set);
        for (int cpu : cores) CPU_SET(cpu, &set);
        sched_setaffinity(gettid(), sizeof(set), &set);
    }

    struct Memory {
        int gameMb = 0; // 게임이 차지한 물리 메모리
        int freeMb = 0; // 시스템이 아직 내줄 수 있는 메모리
    };
    inline Memory readMemory() {
        auto find = [](char const* path, char const* format) {
            long kb = 0;
            if (auto file = std::fopen(path, "re")) {
                char line[128];
                while (std::fgets(line, sizeof(line), file) && std::sscanf(line, format, &kb) != 1) {}
                std::fclose(file);
            }
            return static_cast<int>(kb / 1024);
        };
        return { find("/proc/self/status", "VmRSS: %ld kB"), find("/proc/meminfo", "MemAvailable: %ld kB") };
    }

    // Android 13(API 33)부터 있는 ADPF Performance Hint API. 낮은 버전에서도 모드가 로드되도록 실행 중에 찾는다.
    class PerfHint {
    public:
        // GL 스레드에서 부를 것
        void report(double ms, double targetMs) {
            if (!m_lib) return;
            if (int tid = gettid(); tid != m_tid) open(tid, targetMs); // GL 스레드가 새로 만들어진 경우 포함
            if (m_session) m_report(m_session, static_cast<std::int64_t>(ms * 1e6));
        }
        bool working() const { return m_session != nullptr; }

    private:
        void open(int tid, double targetMs) {
            m_tid = tid;
            auto getManager = reinterpret_cast<void* (*)()>(dlsym(m_lib, "APerformanceHint_getManager"));
            auto create = reinterpret_cast<void* (*)(void*, std::int32_t const*, std::size_t, std::int64_t)>(
                dlsym(m_lib, "APerformanceHint_createSession")
            );
            auto close = reinterpret_cast<void (*)(void*)>(dlsym(m_lib, "APerformanceHint_closeSession"));
            m_report = reinterpret_cast<int (*)(void*, std::int64_t)>(
                dlsym(m_lib, "APerformanceHint_reportActualWorkDuration")
            );
            if (m_session && close) close(m_session);
            m_session = nullptr;
            void* manager = getManager ? getManager() : nullptr;
            if (!manager || !create || !m_report) return;
            std::int32_t id = tid;
            m_session = create(manager, &id, 1, static_cast<std::int64_t>((targetMs > 0 ? targetMs : 16.667) * 1e6));
        }

        void* m_lib = dlopen("libandroid.so", RTLD_NOW);
        void* m_session = nullptr;
        int (*m_report)(void*, std::int64_t) = nullptr;
        int m_tid = 0;
    };
}

#endif
