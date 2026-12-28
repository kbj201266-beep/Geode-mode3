#include "Quality.hpp"

#include "ScaledTarget.hpp"
#include "Session.hpp"

#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCParticleSystem.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <algorithm>
#include <cmath>

#ifdef GEODE_IS_ANDROID
    #include <EGL/egl.h>
#endif

using namespace geode::prelude;
using namespace gro;

namespace {
    bool installed() {
        static bool const v = Mod::get()->getSettingValue<bool>("optimize");
        return v;
    }

    int s_resolution = 100;
    int s_particles = 100;
    std::string s_disabled; // 비어 있지 않으면 쓰지 않는 이유
    std::string s_noScaling;

    ScaledTarget s_target;
    void* s_context = nullptr;
    bool s_checked = false; // 게임의 렌더 텍스처와 함께 쓸 수 있는지 확인했는가

    void* currentContext() {
#ifdef GEODE_IS_ANDROID
        return eglGetCurrentContext();
#else
        return wglGetCurrentContext();
#endif
    }

    bool scaling() { return s_resolution < 100 && s_disabled.empty() && s_noScaling.empty(); }

    // 셰이더 효과는 CCRenderTexture를 쓴다. 그것이 끝난 뒤에도 계속 작은 텍스처에 그려지는지 실제로 해 본다.
    bool worksWithRenderTextures() {
        auto texture = CCRenderTexture::create(8, 8);
        if (!texture) return false;
        texture->begin();
        texture->end();
        return s_target.drawingHere();
    }

    bool beginScaled() {
        if (!scaling() || s_target.active() || glIsEnabled(GL_SCISSOR_TEST)) return false;
        if (auto context = currentContext(); context != s_context) {
            s_context = context;
            s_target.forget();
        }
        GLint view[4];
        glGetIntegerv(GL_VIEWPORT, view);
        auto scaled = [](GLint size) { return std::max(1, static_cast<int>(std::lround(size * s_resolution / 100.0))); };
        ccGLBindTexture2D(0); // 텍스처를 다시 만들면 같은 번호가 나올 수 있으므로 게임의 기억을 비운다
        if (!s_target.prepare(scaled(view[2]), scaled(view[3]))) {
            s_noScaling = "not supported by this GPU";
            log::error("Level Resolution: {}", s_noScaling);
            return false;
        }
        if (!s_target.begin()) return false; // 컨텍스트가 바뀌었다. 다음 프레임에 다시 만든다.
        if (!s_checked) {
            s_checked = true;
            if (!worksWithRenderTextures()) {
                s_target.end();
                s_noScaling = "not compatible with this game setup";
                log::error("Level Resolution: {}", s_noScaling);
                return false;
            }
        }
        return true;
    }

    void endScaled() {
        s_target.end();
        // 곧 전부 덮어쓴다. 먼저 지우면 모바일 GPU가 이전 내용을 메모리에서 읽어 오지 않아도 된다.
        auto view = s_target.outerViewport();
        auto screen = CCEGLView::get()->getFrameSize();
        if (view[0] == 0 && view[1] == 0 && view[2] >= static_cast<int>(screen.width)
            && view[3] >= static_cast<int>(screen.height)) {
            glClear(GL_COLOR_BUFFER_BIT);
        }
        ccGLBindVAO(0);
        ccGLEnableVertexAttribs(kCCVertexAttribFlag_Position);
        ccGLUseProgram(s_target.program());
        ccGLBindTexture2D(s_target.texture());
        ccGLBlendFunc(GL_ONE, GL_ZERO);
        s_target.draw();
    }
}
static_assert(kCCVertexAttrib_Position == 0);

class $modify(QualityGameLayer, GJBaseGameLayer) {
    static void onModify(auto& self) {
        expectHooks(self, { "GJBaseGameLayer::visit" }, installed());
    }
    void visit() {
        if (static_cast<GJBaseGameLayer*>(PlayLayer::get()) != this || !beginScaled()) return GJBaseGameLayer::visit();
        GJBaseGameLayer::visit();
        endScaled();
    }
};

class $modify(QualityDirector, CCDirector) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCDirector::setViewport" }, installed());
    }
    void setViewport() {
        CCDirector::setViewport();
        s_target.fixViewport();
    }
};

class $modify(QualityParticles, CCParticleSystem) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCParticleSystem::update" }, installed());
    }
    // 새 파티클이 나오는 속도만 줄인다. 수명, 움직임, 색은 그대로다.
    void update(float dt) {
        if (quality::particles() >= 100 || !PlayLayer::get()) return CCParticleSystem::update(dt);
        Ref<CCParticleSystem> keep = this; // 다 끝난 파티클은 update 안에서 스스로 지워질 수 있다
        float rate = m_fEmissionRate;
        float reduced = rate * static_cast<float>(s_particles) / 100;
        m_fEmissionRate = reduced;
        CCParticleSystem::update(dt);
        if (m_fEmissionRate == reduced) m_fEmissionRate = rate;
    }
};

namespace gro::quality {
    void onGameLoaded() {
        if (!installed()) return;
        // 재시작 없이 바로 적용된다
        auto follow = [](char const* key, int& value) {
            value = static_cast<int>(Mod::get()->getSettingValue<int64_t>(key));
            listenForSettingChanges<int64_t>(key, [&value](int64_t v) { value = static_cast<int>(v); });
        };
        follow("level-resolution", s_resolution);
        follow("particle-amount", s_particles);
    }

    void onLevelLoaded() {
        if (s_resolution < 100 || !s_target.exists()) return;
        if (currentContext() != s_context) return s_target.forget();
        ccGLBindTexture2D(0);
        s_target.destroy();
    }

    void disable(std::string reason) { s_disabled = std::move(reason); }

    int resolution() { return scaling() ? s_resolution : 100; }
    int particles() { return s_disabled.empty() ? s_particles : 100; }

    std::string summary() {
        if (s_resolution >= 100 && s_particles >= 100) return "";
        if (!s_disabled.empty()) return fmt::format("quality options: {}\n", s_disabled);
        auto level = s_noScaling.empty() ? fmt::format("{}%", s_resolution) : s_noScaling;
        return fmt::format("level resolution {} | particles {}%\n", level, s_particles);
    }
}
