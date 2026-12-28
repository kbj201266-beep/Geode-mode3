// 원본 함수를 그대로 부르면서 비용만 줄이는 최적화들.
// 그리기 순서, 정점 값, 게임 로직은 다시 구현하지 않는다.

#include "Optimizer.hpp"

#include "AbTuner.hpp"
#include "Session.hpp"
#include "WorkerPool.hpp"

#include <Geode/modify/CCSpriteBatchNode.hpp>
#include <Geode/modify/CCTextureAtlas.hpp>
#include <algorithm>
#include <chrono>
#include <optional>
#include <thread>

#ifdef GEODE_IS_ANDROID
    #include <dlfcn.h>
    #include <unistd.h>
#endif

using namespace geode::prelude;

namespace {
    // 이보다 작은 배치는 얻을 것보다 부가 비용이 크다
    constexpr unsigned int kMinStreamQuads = 64;
    constexpr unsigned int kMinParallelSprites = 1024;
    constexpr std::size_t kGrain = 256;

    gro::AbTuner s_stream;
    gro::AbTuner s_parallel;

    bool setting(char const* key) {
        return Mod::get()->getSettingValue<bool>("optimize") && Mod::get()->getSettingValue<bool>(key);
    }

    // 튜너가 측정 중일 때만 시간을 잰다. 평소에는 비용이 없다.
    class Probe {
    public:
        explicit Probe(gro::AbTuner& tuner) : m_tuner(tuner) {
            if (tuner.probing()) m_start = std::chrono::steady_clock::now();
        }
        ~Probe() {
            if (m_start) {
                m_tuner.add(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - *m_start).count());
            }
        }
        Probe(Probe const&) = delete;
        Probe& operator=(Probe const&) = delete;

    private:
        gro::AbTuner& m_tuner;
        std::optional<std::chrono::steady_clock::time_point> m_start;
    };

    gro::WorkerPool& pool() {
        // 게임이 종료될 때 스레드를 기다리다 멈추지 않도록 일부러 해제하지 않는다
        static auto* instance = [] {
            int cores = static_cast<int>(std::thread::hardware_concurrency());
#ifdef GEODE_IS_ANDROID
            int most = 2; // 큰 코어가 2~4개뿐이고 메인 스레드와 드라이버도 그중 하나씩 쓴다
#else
            int most = 3;
#endif
            return new gro::WorkerPool(static_cast<unsigned>(std::clamp(cores - 2, 0, most)));
        }();
        return *instance;
    }
}

class $modify(StreamAtlas, CCTextureAtlas) {
    static void onModify(auto& self) {
        gro::expectHooks(self, { "cocos2d::CCTextureAtlas::drawNumberOfQuads" }, gro::opt::streamEnabled());
    }

    // 원본은 바뀐 쿼드를 glBufferSubData로 덮어쓴다. GPU가 아직 그 버퍼로 그리고 있으면 드라이버가
    // CPU를 세운다. 먼저 새 저장소를 받아(orphaning) 채우고 dirty를 내리면 원본은 그리기만 한다.
    void drawNumberOfQuads(unsigned int n, unsigned int start) {
        if (!m_bDirty || n < kMinStreamQuads || !m_pQuads || !m_pBuffersVBO[0] || start + n > m_uCapacity) {
            return CCTextureAtlas::drawNumberOfQuads(n, start);
        }
        Probe probe(s_stream);
        if (s_stream.active()) {
            auto used = std::min(std::max(m_uTotalQuads, start + n), m_uCapacity);
            glBindBuffer(GL_ARRAY_BUFFER, m_pBuffersVBO[0]);
            glBufferData(
                GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(m_pQuads[0]) * m_uCapacity), nullptr, GL_STREAM_DRAW
            );
            glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(sizeof(m_pQuads[0]) * used), m_pQuads);
            m_bDirty = false; // 버퍼 바인딩은 원본이 다시 하고, 끝날 때 스스로 푼다
        }
        CCTextureAtlas::drawNumberOfQuads(n, start);
    }
};

class $modify(ParallelBatchNode, CCSpriteBatchNode) {
    static void onModify(auto& self) {
        gro::expectHooks(self, { "cocos2d::CCSpriteBatchNode::draw" }, gro::opt::parallelEnabled());
    }

    // 원본 draw는 자식마다 updateTransform을 부른다. 자식끼리는 서로 다른 스프라이트와 서로 다른 쿼드만
    // 쓰므로 같은 함수를 여러 스레드에서 먼저 불러 둔다. 이어서 원본이 다시 불러도 dirty가 내려가 있어 바로 끝난다.
    void draw() {
        auto kids = m_pChildren ? m_pChildren->data : nullptr;
        if (!kids || kids->num < kMinParallelSprites || !m_pobTextureAtlas || !m_pobTextureAtlas->getTotalQuads()) {
            return CCSpriteBatchNode::draw();
        }
        Probe probe(s_parallel);
        if (s_parallel.active()) {
            pool().parallelFor(kids->num, kGrain, [kids](std::size_t begin, std::size_t end) {
                for (auto i = begin; i < end; ++i) static_cast<CCNode*>(kids->arr[i])->updateTransform();
            });
        }
        CCSpriteBatchNode::draw();
    }
};

#ifdef GEODE_IS_ANDROID
namespace {
    // Android 13(API 33)부터 있는 ADPF Performance Hint API. 낮은 버전에서도 모드가 로드되도록 실행 중에 찾는다.
    class PerfHint {
    public:
        void report(double ms) {
            if (!m_lib) return;
            if (int tid = gettid(); tid != m_tid) open(tid); // GL 스레드가 새로 만들어진 경우 포함
            if (m_session) m_report(m_session, static_cast<int64_t>(ms * 1e6));
        }
        bool working() const { return m_session != nullptr; }

    private:
        void open(int tid) {
            m_tid = tid;
            auto getManager = reinterpret_cast<void* (*)()>(dlsym(m_lib, "APerformanceHint_getManager"));
            auto create = reinterpret_cast<void* (*)(void*, int32_t const*, size_t, int64_t)>(
                dlsym(m_lib, "APerformanceHint_createSession")
            );
            auto close = reinterpret_cast<void (*)(void*)>(dlsym(m_lib, "APerformanceHint_closeSession"));
            m_report = reinterpret_cast<int (*)(void*, int64_t)>(
                dlsym(m_lib, "APerformanceHint_reportActualWorkDuration")
            );
            if (m_session && close) close(m_session);
            m_session = nullptr;
            void* manager = getManager ? getManager() : nullptr;
            if (!manager || !create || !m_report) return;
            int32_t id = tid;
            auto target = static_cast<int64_t>(CCDirector::get()->getAnimationInterval() * 1e9);
            m_session = create(manager, &id, 1, target > 0 ? target : 16'666'666);
        }

        void* m_lib = dlopen("libandroid.so", RTLD_NOW);
        void* m_session = nullptr;
        int (*m_report)(void*, int64_t) = nullptr;
        int m_tid = 0;
    };

    PerfHint& perfHint() {
        static PerfHint instance;
        return instance;
    }
}
#endif

namespace gro::opt {
    bool streamEnabled() {
        static bool const v = setting("opt-stream");
        return v;
    }
    bool parallelEnabled() {
        static bool const v = setting("opt-parallel");
        return v;
    }
    bool perfHintEnabled() {
#ifdef GEODE_IS_ANDROID
        static bool const v = setting("opt-perf-hint");
        return v;
#else
        return false;
#endif
    }
    bool anyEnabled() { return streamEnabled() || parallelEnabled() || perfHintEnabled(); }

    void onLevelLoaded() {
        s_stream.restart();
        s_parallel.restart();
    }

    void endFrame() {
        if (streamEnabled()) s_stream.endFrame(!s_parallel.probing());
        if (parallelEnabled()) s_parallel.endFrame(!s_stream.probing());
    }

    void reportWork([[maybe_unused]] double cpuMs) {
#ifdef GEODE_IS_ANDROID
        if (perfHintEnabled()) perfHint().report(cpuMs);
#endif
    }

    matjson::Value toJson() {
        auto tuned = [](bool enabled, AbTuner const& t) {
            auto v = matjson::Value::object();
            v["enabled"] = enabled;
            v["measured"] = t.decided();
            v["in_use"] = t.chosen();
            v["off_ms"] = t.offMs();
            v["on_ms"] = t.onMs();
            return v;
        };
        auto out = matjson::Value::object();
        out["stream_upload"] = tuned(streamEnabled(), s_stream);
        out["parallel_transforms"] = tuned(parallelEnabled(), s_parallel);
        auto hint = matjson::Value::object();
        hint["enabled"] = perfHintEnabled();
#ifdef GEODE_IS_ANDROID
        hint["in_use"] = perfHintEnabled() && perfHint().working();
#else
        hint["in_use"] = false;
#endif
        out["perf_hint"] = hint;
        return out;
    }

    std::string summary() {
        auto state = [](bool enabled, AbTuner const& t) -> std::string {
            if (!enabled) return "off";
            if (!t.decided()) return "measuring";
            return fmt::format("{} ({:.2f} -> {:.2f} ms)", t.chosen() ? "in use" : "not faster", t.offMs(), t.onMs());
        };
        return fmt::format(
            "stream {} | parallel {}", state(streamEnabled(), s_stream), state(parallelEnabled(), s_parallel)
        );
    }
}
