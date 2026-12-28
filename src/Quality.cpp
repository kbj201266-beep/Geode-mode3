#include "Quality.hpp"

#include "Session.hpp"

#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/CCParticleSystem.hpp>

using namespace geode::prelude;
using namespace gro;

namespace {
    bool installed() {
        static bool const v = Mod::get()->getSettingValue<bool>("optimize");
        return v;
    }
    int s_particles = 100;
    std::string s_disabled; // 비어 있지 않으면 쓰지 않는 이유
}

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
        s_particles = static_cast<int>(Mod::get()->getSettingValue<int64_t>("particle-amount"));
        listenForSettingChanges<int64_t>("particle-amount", [](int64_t v) { s_particles = static_cast<int>(v); });
    }

    void disable(std::string reason) { s_disabled = std::move(reason); }
    int particles() { return s_disabled.empty() ? s_particles : 100; }

    std::string summary() {
        if (s_particles >= 100) return "";
        return fmt::format("particles {}\n", s_disabled.empty() ? fmt::format("{}%", s_particles) : s_disabled);
    }
}
