#pragma once
// 함수별 CPU 시간을 재는 계층형 프로파일러. 게임/Geode에 의존하지 않는다.
// 게임의 렌더링과 로직은 모두 메인 스레드에서 돌기 때문에 락을 쓰지 않는다.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace gro {
    enum class Scope : std::uint8_t {
        DrawScene, SwapBuffers, Scheduler,
        GameUpdate, ProcessCommands, Collisions,
        MoveStep, Move, Rotate, Transform, Area,
        Effects, Colors,
        PreVisibility, Visibility, Camera, Particles, ShaderUpdate,
        GameVisit, ShaderVisit,
        BatchDraw, BatchSort, AtlasDraw, ParticleDraw,
        Count
    };
    inline constexpr std::size_t kScopeCount = static_cast<std::size_t>(Scope::Count);

    inline constexpr std::array<char const*, kScopeCount> kScopeNames {
        "CCDirector::drawScene", "CCEGLView::swapBuffers", "CCScheduler::update",
        "GJBaseGameLayer::update", "GJBaseGameLayer::processCommands", "GJBaseGameLayer::checkCollisions",
        "GJBaseGameLayer::processMoveActionsStep", "GJBaseGameLayer::processMoveActions",
        "GJBaseGameLayer::processRotationActions", "GJBaseGameLayer::processTransformActions",
        "GJBaseGameLayer::processAreaActions",
        "GJEffectManager::updateEffects", "GJEffectManager::processColors",
        "GJBaseGameLayer::preUpdateVisibility", "PlayLayer::updateVisibility", "GJBaseGameLayer::updateCamera",
        "GJBaseGameLayer::updateParticles", "GJBaseGameLayer::updateShaderLayer",
        "GJBaseGameLayer::visit", "ShaderLayer::visit",
        "CCSpriteBatchNode::draw", "CCSpriteBatchNode::sortAllChildren",
        "CCTextureAtlas::drawNumberOfQuads", "CCParticleSystemQuad::draw",
    };

    struct ScopeTotals {
        double inclusiveMs = 0; // 안에서 부른 다른 스코프까지 포함
        double exclusiveMs = 0; // 다른 스코프를 뺀 순수 시간. 모두 더하면 전체 시간이 된다.
        std::uint64_t calls = 0;
    };
    using ScopeTable = std::array<ScopeTotals, kScopeCount>;

    class Profiler {
    public:
        using Clock = std::chrono::steady_clock;

        static Profiler& get() {
            static Profiler instance;
            return instance;
        }

        // 현재 프레임의 누적값을 꺼내고 0으로 되돌린다.
        ScopeTable takeFrame() {
            auto out = m_frame;
            m_frame = {};
            return out;
        }

        // 이번 프레임에 배치로 그린 쿼드(스프라이트) 수
        void addQuads(unsigned int n) { m_quads += n; }
        std::uint64_t takeQuads() {
            auto out = m_quads;
            m_quads = 0;
            return out;
        }

        class Timer {
        public:
            explicit Timer(Scope scope) : m_scope(static_cast<std::size_t>(scope)), m_parent(s_top) {
                s_top = this;
                ++s_depth[m_scope];
                m_start = Clock::now();
            }
            ~Timer() {
                double ms = std::chrono::duration<double, std::milli>(Clock::now() - m_start).count();
                auto& t = Profiler::get().m_frame[m_scope];
                // 재귀 호출이면 바깥쪽에서만 inclusive에 더해 이중 계산을 막는다.
                if (--s_depth[m_scope] == 0) t.inclusiveMs += ms;
                t.exclusiveMs += ms - m_childMs;
                ++t.calls;
                if (m_parent) m_parent->m_childMs += ms;
                s_top = m_parent;
            }
            Timer(Timer const&) = delete;
            Timer& operator=(Timer const&) = delete;

        private:
            std::size_t m_scope;
            Timer* m_parent;
            Clock::time_point m_start;
            double m_childMs = 0;

            static inline Timer* s_top = nullptr;
            static inline std::array<int, kScopeCount> s_depth {};
        };

    private:
        ScopeTable m_frame {};
        std::uint64_t m_quads = 0;
    };
}
