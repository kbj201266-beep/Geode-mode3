// 측정용 훅. tools/hooks.txt 의 함수만 후킹한다. 모든 훅은 원본을 그대로 부르며 인자와 반환값을 바꾸지 않는다.
// 목록을 고치면 tools/verify_hooks.py 로 다시 확인할 것.

#include "Optimizer.hpp"
#include "Quality.hpp"
#include "Session.hpp"

#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCEGLView.hpp>
#include <Geode/modify/CCParticleSystemQuad.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/CCSpriteBatchNode.hpp>
#include <Geode/modify/CCTextureAtlas.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GJEffectManager.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/ShaderLayer.hpp>
#include <chrono>

using namespace geode::prelude;
using namespace gro;

namespace {
    double elapsedMs(std::chrono::steady_clock::time_point from) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    }
}

#ifdef GEODE_IS_WINDOWS
class $modify(FrameEGLView, CCEGLView) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCEGLView::swapBuffers" }, true);
    }
    void swapBuffers() {
        auto& session = Session::get();
        session.endGpu();
        auto start = std::chrono::steady_clock::now();
        {
            Profiler::Timer t(Scope::SwapBuffers);
            CCEGLView::swapBuffers();
        }
        session.onFrame(elapsedMs(start));
        session.beginGpu();
    }
};
#else
// 안드로이드의 cocos swapBuffers는 비어 있고, 화면 교체는 drawScene이 끝난 뒤 자바 쪽에서 일어난다.
// 그래서 drawScene을 프레임으로 보고, 다음 drawScene까지의 빈 시간을 화면 교체 대기로 센다.
class $modify(FrameDirector, CCDirector) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCDirector::drawScene" }, true);
    }
    void drawScene() {
        static auto s_lastEnd = std::chrono::steady_clock::now();
        double gap = elapsedMs(s_lastEnd);
        auto& session = Session::get();
        session.beginGpu();
        {
            Profiler::Timer t(Scope::DrawScene);
            CCDirector::drawScene();
        }
        session.endGpu();
        s_lastEnd = std::chrono::steady_clock::now();
        session.onFrame(gap);
    }
};

// 키보드가 없으므로 일시정지 메뉴에 버튼을 둔다.
class $modify(BenchPauseLayer, PauseLayer) {
    static void onModify(auto& self) {
        expectHooks(self, { "PauseLayer::customSetup" }, true);
    }
    void customSetup() {
        PauseLayer::customSetup();
        auto bench = CCMenuItemExt::createSpriteExtra(ButtonSprite::create("Bench", 0.5f), [this](auto) {
            if (Session::get().toggleBenchmarkFromPause()) this->onRestart(nullptr);
        });
        auto overlay = CCMenuItemExt::createSpriteExtra(ButtonSprite::create("Stats", 0.5f), [](auto) {
            Session::get().toggleOverlay();
        });
        auto menu = CCMenu::create();
        menu->setID("menu"_spr);
        menu->setPosition({ 0, 0 });
        bench->setPosition({ 35, 15 });
        overlay->setPosition({ 90, 15 });
        menu->addChild(bench);
        menu->addChild(overlay);
        this->addChild(menu, 10);
    }
};
#endif

class $modify(BasePlayLayer, PlayLayer) {
    static void onModify(auto& self) {
        expectHooks(self, {
            "PlayLayer::setupHasCompleted", "PlayLayer::resetLevel", "PlayLayer::destroyPlayer",
            "PlayLayer::levelComplete", "PlayLayer::pauseGame", "PlayLayer::onQuit",
        }, true);
    }
    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        opt::onLevelLoaded();
        quality::onLevelLoaded();
        log::info("Level loaded: {} objects", m_objects ? m_objects->count() : 0);
    }
    void resetLevel() {
        PlayLayer::resetLevel();
        Session::get().onLevelReset();
    }
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        PlayLayer::destroyPlayer(player, object);
        // 무적 상태 등에서는 호출돼도 죽지 않으므로 결과를 확인한다.
        if ((m_player1 && m_player1->m_isDead) || (m_player2 && m_player2->m_isDead)) {
            Session::get().onPlayerDied();
        }
    }
    void levelComplete() {
        Session::get().onLevelComplete();
        PlayLayer::levelComplete();
    }
    void pauseGame(bool unfocused) {
        PlayLayer::pauseGame(unfocused);
        if (m_isPaused) Session::get().onPause(); // 게임이 일시정지를 거부하는 경우가 있다
    }
    void onQuit() {
        Session::get().onQuit();
        PlayLayer::onQuit();
    }
};

// ---- 여기부터는 프로파일 모드에서만 설치된다 ----

#ifdef GEODE_IS_WINDOWS // 안드로이드에서는 위의 FrameDirector가 같은 시간을 잰다
class $modify(ProfDirector, CCDirector) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCDirector::drawScene" }, Session::profiling());
    }
    void drawScene() {
        Profiler::Timer t(Scope::DrawScene);
        CCDirector::drawScene();
    }
};
#endif

class $modify(ProfScheduler, CCScheduler) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCScheduler::update" }, Session::profiling());
    }
    void update(float dt) {
        Profiler::Timer t(Scope::Scheduler);
        CCScheduler::update(dt);
    }
};

class $modify(ProfGameLayer, GJBaseGameLayer) {
    static void onModify(auto& self) {
        expectHooks(self, {
            "GJBaseGameLayer::update", "GJBaseGameLayer::processCommands", "GJBaseGameLayer::checkCollisions",
            "GJBaseGameLayer::processMoveActionsStep", "GJBaseGameLayer::processMoveActions",
            "GJBaseGameLayer::processRotationActions", "GJBaseGameLayer::processTransformActions",
            "GJBaseGameLayer::processAreaActions", "GJBaseGameLayer::preUpdateVisibility",
            "GJBaseGameLayer::updateCamera", "GJBaseGameLayer::updateParticles",
            "GJBaseGameLayer::updateShaderLayer", "GJBaseGameLayer::visit",
        }, Session::profiling());
    }
    void update(float dt) {
        Profiler::Timer t(Scope::GameUpdate);
        GJBaseGameLayer::update(dt);
    }
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        Profiler::Timer t(Scope::ProcessCommands);
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
    int checkCollisions(PlayerObject* object, float dt, bool ignoreDamage) {
        Profiler::Timer t(Scope::Collisions);
        return GJBaseGameLayer::checkCollisions(object, dt, ignoreDamage);
    }
    void processMoveActionsStep(float dt, bool visibleFrame) {
        Profiler::Timer t(Scope::MoveStep);
        GJBaseGameLayer::processMoveActionsStep(dt, visibleFrame);
    }
    void processMoveActions() {
        Profiler::Timer t(Scope::Move);
        GJBaseGameLayer::processMoveActions();
    }
    void processRotationActions() {
        Profiler::Timer t(Scope::Rotate);
        GJBaseGameLayer::processRotationActions();
    }
    void processTransformActions(bool visibleFrame) {
        Profiler::Timer t(Scope::Transform);
        GJBaseGameLayer::processTransformActions(visibleFrame);
    }
    void processAreaActions(float dt, bool visibleFrame) {
        Profiler::Timer t(Scope::Area);
        GJBaseGameLayer::processAreaActions(dt, visibleFrame);
    }
    void preUpdateVisibility(float dt) {
        Profiler::Timer t(Scope::PreVisibility);
        GJBaseGameLayer::preUpdateVisibility(dt);
    }
    void updateCamera(float dt) {
        Profiler::Timer t(Scope::Camera);
        GJBaseGameLayer::updateCamera(dt);
    }
    void updateParticles(float dt) {
        Profiler::Timer t(Scope::Particles);
        GJBaseGameLayer::updateParticles(dt);
    }
    void updateShaderLayer(float dt) {
        Profiler::Timer t(Scope::ShaderUpdate);
        GJBaseGameLayer::updateShaderLayer(dt);
    }
    void visit() {
        Profiler::Timer t(Scope::GameVisit);
        GJBaseGameLayer::visit();
    }
};

class $modify(ProfPlayLayer, PlayLayer) {
    static void onModify(auto& self) {
        expectHooks(self, { "PlayLayer::updateVisibility" }, Session::profiling());
    }
    void updateVisibility(float dt) {
        Profiler::Timer t(Scope::Visibility);
        PlayLayer::updateVisibility(dt);
    }
};

class $modify(ProfEffectManager, GJEffectManager) {
    static void onModify(auto& self) {
        expectHooks(self, { "GJEffectManager::updateEffects", "GJEffectManager::processColors" }, Session::profiling());
    }
    void updateEffects(float dt) {
        Profiler::Timer t(Scope::Effects);
        GJEffectManager::updateEffects(dt);
    }
    void processColors() {
        Profiler::Timer t(Scope::Colors);
        GJEffectManager::processColors();
    }
};

class $modify(ProfShaderLayer, ShaderLayer) {
    static void onModify(auto& self) {
        expectHooks(self, { "ShaderLayer::visit" }, Session::profiling());
    }
    void visit() {
        Profiler::Timer t(Scope::ShaderVisit);
        ShaderLayer::visit();
    }
};

class $modify(ProfBatchNode, CCSpriteBatchNode) {
    static void onModify(auto& self) {
        expectHooks(self, {
            "cocos2d::CCSpriteBatchNode::draw", "cocos2d::CCSpriteBatchNode::sortAllChildren",
        }, Session::profiling());
        // 최적화 훅보다 바깥에서 재야 최적화에 든 비용까지 함께 잡힌다
        (void)self.setHookPriorityPre("cocos2d::CCSpriteBatchNode::draw", Priority::First);
    }
    void draw() {
        Profiler::Timer t(Scope::BatchDraw);
        CCSpriteBatchNode::draw();
    }
    void sortAllChildren() {
        Profiler::Timer t(Scope::BatchSort);
        CCSpriteBatchNode::sortAllChildren();
    }
};

class $modify(ProfTextureAtlas, CCTextureAtlas) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCTextureAtlas::drawNumberOfQuads" }, Session::profiling());
        (void)self.setHookPriorityPre("cocos2d::CCTextureAtlas::drawNumberOfQuads", Priority::First);
    }
    void drawNumberOfQuads(unsigned int n, unsigned int start) {
        Profiler::Timer t(Scope::AtlasDraw);
        Profiler::get().addQuads(n);
        CCTextureAtlas::drawNumberOfQuads(n, start);
    }
};

class $modify(ProfParticleQuad, CCParticleSystemQuad) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCParticleSystemQuad::draw" }, Session::profiling());
    }
    void draw() {
        Profiler::Timer t(Scope::ParticleDraw);
        CCParticleSystemQuad::draw();
    }
};
