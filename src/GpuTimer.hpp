#pragma once
// 타임스탬프 쿼리로 GPU 시간을 잰다. 결과는 준비된 것만 읽으므로 CPU를 멈추지 않는다.
// Windows는 GL 3.3 / ARB_timer_query, 안드로이드는 EXT_disjoint_timer_query를 쓴다.
//
// spanMs: 프레임의 첫 명령부터 마지막 명령까지 GPU 시계로 잰 시간. GPU가 CPU의 명령을
//         기다리며 쉰 시간도 들어 있으므로 "GPU 작업량"의 상한값이다.
// lagMs : CPU가 마지막 명령을 낸 시점부터 GPU가 그것을 끝낼 때까지의 시간.
//         0에 가까우면 GPU가 CPU를 기다리는 상태(CPU 병목), 프레임 시간만큼 크면 GPU 병목이다.

#include <Geode/Geode.hpp>
#include <array>
#include <cstring>
#include <optional>

#ifdef GEODE_IS_ANDROID
    #include <EGL/egl.h>
#endif

namespace gro {
    struct GpuSample {
        double spanMs = 0;
        double lagMs = 0;
    };

    class GpuTimer {
    public:
        bool init() {
            m_ready = loadFunctions();
            if (m_ready) {
                for (auto& s : m_slots) m_genQueries(2, s.queries);
            }
            return m_ready;
        }

        void beginFrame() {
            if (!m_ready) return;
            auto& s = m_slots[m_write];
            m_open = !s.pending; // 8프레임 넘게 밀렸으면 이번 프레임은 재지 않는다
            if (m_open) m_queryCounter(s.queries[0], kTimestamp);
        }

        void endFrame() {
            if (!m_ready || !m_open) return;
            auto& s = m_slots[m_write];
            m_getInteger64(kTimestamp, &s.submitted);
            m_queryCounter(s.queries[1], kTimestamp);
            s.pending = true;
            m_open = false;
            m_write = (m_write + 1) % m_slots.size();
        }

        std::optional<GpuSample> poll() {
            if (!m_ready) return std::nullopt;
            auto& s = m_slots[m_read];
            if (!s.pending) return std::nullopt;
            GLint available = 0;
            m_getQueryiv(s.queries[1], kResultAvailable, &available);
            if (!available) return std::nullopt;
            GLuint64 begin = 0, end = 0;
            m_getQueryui64v(s.queries[0], kResult, &begin);
            m_getQueryui64v(s.queries[1], kResult, &end);
            s.pending = false;
            m_read = (m_read + 1) % m_slots.size();
#ifdef GEODE_IS_ANDROID
            GLint disjoint = 0; // 클럭 변경 등으로 측정이 깨졌으면 버린다
            glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
            if (disjoint) return std::nullopt;
#endif
            return GpuSample {
                static_cast<double>(end - begin) / 1e6,
                static_cast<double>(static_cast<std::int64_t>(end) - static_cast<std::int64_t>(s.submitted)) / 1e6,
            };
        }

    private:
        // 두 확장이 같은 값을 쓴다
        static constexpr GLenum kTimestamp = 0x8E28;
        static constexpr GLenum kResult = 0x8866;
        static constexpr GLenum kResultAvailable = 0x8867;

        bool loadFunctions() {
#ifdef GEODE_IS_WINDOWS
            if (!GLEW_VERSION_3_3 && !GLEW_ARB_timer_query) return false;
            m_genQueries = __glewGenQueries;
            m_queryCounter = __glewQueryCounter;
            m_getQueryiv = __glewGetQueryObjectiv;
            m_getQueryui64v = __glewGetQueryObjectui64v;
            m_getInteger64 = __glewGetInteger64v;
#else
            auto extensions = reinterpret_cast<char const*>(glGetString(GL_EXTENSIONS));
            if (!extensions || !std::strstr(extensions, "GL_EXT_disjoint_timer_query")) return false;
            auto load = [](auto& fn, char const* name) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(eglGetProcAddress(name));
            };
            load(m_genQueries, "glGenQueriesEXT");
            load(m_queryCounter, "glQueryCounterEXT");
            load(m_getQueryiv, "glGetQueryObjectivEXT");
            load(m_getQueryui64v, "glGetQueryObjectui64vEXT");
            load(m_getInteger64, "glGetInteger64vEXT");
#endif
            if (!m_genQueries || !m_queryCounter || !m_getQueryiv || !m_getQueryui64v || !m_getInteger64) return false;
#ifdef GEODE_IS_ANDROID
            // 확장은 있어도 타임스탬프를 지원하지 않는 GPU는 비트 수가 0이다
            auto getQuery = reinterpret_cast<PFNGLGETQUERYIVEXTPROC>(eglGetProcAddress("glGetQueryivEXT"));
            GLint bits = 0;
            if (getQuery) getQuery(kTimestamp, GL_QUERY_COUNTER_BITS_EXT, &bits);
            if (!bits) return false;
#endif
            return true;
        }

#ifdef GEODE_IS_WINDOWS
        PFNGLGENQUERIESPROC m_genQueries = nullptr;
        PFNGLQUERYCOUNTERPROC m_queryCounter = nullptr;
        PFNGLGETQUERYOBJECTIVPROC m_getQueryiv = nullptr;
        PFNGLGETQUERYOBJECTUI64VPROC m_getQueryui64v = nullptr;
        PFNGLGETINTEGER64VPROC m_getInteger64 = nullptr;
#else
        PFNGLGENQUERIESEXTPROC m_genQueries = nullptr;
        PFNGLQUERYCOUNTEREXTPROC m_queryCounter = nullptr;
        PFNGLGETQUERYOBJECTIVEXTPROC m_getQueryiv = nullptr;
        PFNGLGETQUERYOBJECTUI64VEXTPROC m_getQueryui64v = nullptr;
        // 확장 문서에는 있지만 NDK의 gl2ext.h에는 타입 선언이 없다
        void(GL_APIENTRYP m_getInteger64)(GLenum pname, GLint64* data) = nullptr;
#endif

        struct Slot {
            GLuint queries[2] {};
            GLint64 submitted = 0;
            bool pending = false;
        };
        std::array<Slot, 8> m_slots;
        std::size_t m_write = 0;
        std::size_t m_read = 0;
        bool m_ready = false;
        bool m_open = false;
    };
}
