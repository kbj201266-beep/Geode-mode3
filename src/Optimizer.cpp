// 화면과 게임 진행은 그대로 두고 비용만 줄이는 최적화들.
// 그리기 순서, 정점 값, 게임 로직은 다시 구현하지 않고 원본 함수를 그대로 부른다.

#include "Optimizer.hpp"

#include "AbTuner.hpp"
#include "AndroidSystem.hpp"
#include "AtlasUploader.hpp"
#include "BatchSort.hpp"
#include "CrashFlag.hpp"
#include "LastExit.hpp"
#include "ModHooks.hpp"
#include "Moves.hpp"
#include "Quality.hpp"
#include "Session.hpp"
#include "WorkerPool.hpp"

#ifdef GEODE_IS_ANDROID
    #include <Geode/cocos/platform/android/jni/JniHelper.h>
#endif
#include <Geode/modify/CCParticleSystemQuad.hpp>
#include <Geode/modify/CCSprite.hpp>
#include <Geode/modify/CCSpriteBatchNode.hpp>
#include <Geode/modify/CCTextureAtlas.hpp>
#include <algorithm>
#include <chrono>
#include <optional>
#include <thread>
#include <unordered_map>

using namespace geode::prelude;
using namespace gro;

static_assert(sizeof(cull::Quad) == sizeof(ccV3F_C4B_T2F_Quad) && sizeof(cull::Vertex) == sizeof(ccV3F_C4B_T2F));
static_assert(offsetof(cull::Vertex, r) == offsetof(ccV3F_C4B_T2F, colors));
static_assert(offsetof(cull::Vertex, u) == offsetof(ccV3F_C4B_T2F, texCoords));

namespace {
    constexpr unsigned int kMinQuads = AtlasUploader::kMinQuads;
    // 여러 코어로 나눌 배치. 크기에 따라 얻는 것과 부가 비용이 다르므로 두 무리를 따로 재서 정한다.
    constexpr unsigned int kMinParallelSprites = 192;
    constexpr unsigned int kLargeBatch = 768;

    // 새 버퍼를 받을 때마다 GPU가 이전 것을 다 쓸 때까지 메모리가 잠시 더 든다. 프레임당 이만큼까지만 허용한다.
#ifdef GEODE_IS_ANDROID
    constexpr std::size_t kStreamBudget = 4 << 20;
#else
    constexpr std::size_t kStreamBudget = 64 << 20;
#endif

    // 설정은 게임을 켤 때 한 번 읽는다. 꺼져 있으면 훅 자체를 설치하지 않는다.
    using opt::setting;
    bool cullEnabled() { static bool const v = setting("opt-cull"); return v; }
    bool streamEnabled() { static bool const v = setting("opt-stream"); return v; }
    bool multicoreEnabled() { static bool const v = setting("opt-multicore"); return v; }
    bool sortEnabled() { static bool const v = setting("opt-sort"); return v; }
#ifdef GEODE_IS_ANDROID
    bool threadsEnabled() { static bool const v = setting("opt-threads"); return v; }
    bool perfHintEnabled() { static bool const v = setting("opt-perf-hint"); return v; }
    android::PerfHint& perfHint() { static android::PerfHint instance; return instance; }
#else
    bool threadsEnabled() { return false; }
    bool perfHintEnabled() { return false; }
#endif

    AbTuner s_stream;
    AbTuner s_multicore[2]; // 작은 배치, 큰 배치
    CrashFlag s_crashFlag;
    std::string s_multicoreBlocked; // 비어 있지 않으면 여러 코어를 쓰지 않는 이유

    // 레벨에서 게임이 튕기면 다음 실행부터 의심스러운 기능을 단계적으로 끈다
    enum CrashStage : int {
        AllOn = 0,
        GameDataOff = 1, // 게임의 데이터나 코드를 만지는 기능(여러 코어, 정렬, 모드 훅, 움직이는 오브젝트)을 끔
        AllOff = 2,      // 그리기에 관여하는 기능을 모두 끔
    };
    int s_crashStage = AllOn;
    CrashFlag s_levelFlag; // 레벨 안에 있는 동안 켜져 있다

    struct Stats {
        std::uint64_t frames = 0;
        std::uint64_t quads = 0;     // 그리라고 요청받은 쿼드
        std::uint64_t skipped = 0;   // 그중 화면에 영향이 없어 뺀 쿼드
        std::uint64_t sent = 0;      // 보낸 정점 데이터 (바이트)
        std::uint64_t unchanged = 0; // 내용이 같아 보내지 않은 데이터 (바이트)
        std::uint64_t draws = 0;     // 전부 안 보여서 통째로 없앤 드로우콜
        std::uint64_t sorts = 0;    // 미리 정렬한 횟수
    };
    Stats s_window; // summary()가 비운다
    Stats s_total;  // 레벨에 들어갈 때 비운다
    void count(std::uint64_t Stats::* field, std::uint64_t n) {
        s_window.*field += n;
        s_total.*field += n;
    }

    // 튜너가 측정 중일 때만 시간을 잰다. 평소에는 비용이 없다.
    class Probe {
    public:
        explicit Probe(AbTuner& tuner) : m_tuner(tuner) {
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
        AbTuner& m_tuner;
        std::optional<std::chrono::steady_clock::time_point> m_start;
    };

    WorkerPool& pool() {
        // 게임이 종료될 때 스레드를 기다리다 멈추지 않도록 일부러 해제하지 않는다
        static auto* instance = [] {
            int cores = static_cast<int>(std::thread::hardware_concurrency());
            void (*setup)() = nullptr;
#ifdef GEODE_IS_ANDROID
            // 느린 코어까지 쓰면 그 코어가 끝나기를 기다리게 된다
            if (auto fast = static_cast<int>(android::fastCores().size()); fast >= 2) cores = fast + 1;
            if (threadsEnabled()) setup = &android::preferFastCores;
#endif
            return new WorkerPool(static_cast<unsigned>(std::clamp(cores - 2, 0, 3)), setup);
        }();
        return *instance;
    }

    // 정점 셰이더가 MVP * 위치이고 픽셀 셰이더가 정점 색 * 텍스처인 기본 셰이더일 때만 "안 보임"을 판단할 수 있다
    CCGLProgram* s_defaultShader = nullptr; // 프레임마다 다시 찾는다
    bool usesDefaultShader(CCNode* node) {
        if (!s_defaultShader) {
            s_defaultShader = CCShaderCache::sharedShaderCache()->programForKey(kCCShader_PositionTextureColor);
        }
        return s_defaultShader && node->getShaderProgram() == s_defaultShader;
    }

    // 지금 그리고 있는 배치 노드. 아틀라스 훅은 이 정보가 있을 때만 쿼드를 뺀다.
    struct Batch {
        CCTextureAtlas* atlas = nullptr;
        cull::Blend blend = cull::Blend::Unknown;
    };
    Batch s_batch;
    bool s_atlasDrawn = false; // 아틀라스 훅이 불리면 true

    AtlasUploader s_uploader;
    std::unordered_map<CCTextureAtlas*, AtlasUploader::State> s_atlases;

    cull::Frustum currentFrustum() {
        kmMat4 projection, modelview, mvp;
        kmGLGetMatrix(KM_GL_PROJECTION, &projection);
        kmGLGetMatrix(KM_GL_MODELVIEW, &modelview);
        kmMat4Multiply(&mvp, &projection, &modelview);
        return cull::Frustum(mvp.mat);
    }
}

class $modify(OptTextureAtlas, CCTextureAtlas) {
    static void onModify(auto& self) {
        // 여러 코어 최적화도 배치가 실제로 그려졌는지 확인하는 데 이 훅을 쓴다
        expectHooks(
            self, { "cocos2d::CCTextureAtlas::drawNumberOfQuads" }, cullEnabled() || streamEnabled() || multicoreEnabled()
        );
    }

    // 무엇을 보낼지는 AtlasUploader가 정하고, 바인딩과 그리기는 원본이 그대로 한다
    void drawNumberOfQuads(unsigned int n, unsigned int start) {
        s_atlasDrawn = true;
        bool valid = m_pQuads && m_pIndices && m_pBuffersVBO[0] && m_pBuffersVBO[1] && start + n <= m_uCapacity;
        if (!valid || !n) return CCTextureAtlas::drawNumberOfQuads(n, start);

        AtlasView view {
            reinterpret_cast<cull::Quad const*>(m_pQuads), m_pIndices, m_pBuffersVBO[0], m_pBuffersVBO[1],
            m_uTotalQuads, m_uCapacity, m_bDirty,
        };
        std::optional<cull::Frustum> frustum;
        DrawOptions options;
        if (s_batch.atlas == this) { // 뺄 수 있는 배치일 때만 채워져 있다
            options.frustum = &frustum.emplace(currentFrustum());
            options.blend = s_batch.blend;
        }
        auto known = s_atlases.find(this);
        if (n < kMinQuads) {
            // 보내지 않은 변경은 dirty로 남아 있다가 보일 때 보내진다
            if (AtlasUploader::allHidden(view, n, start, options)) return count(&Stats::draws, 1);
            if (known == s_atlases.end()) return CCTextureAtlas::drawNumberOfQuads(n, start);
        }

        auto& state = known != s_atlases.end() ? known->second : s_atlases[this];
        if (s_crashStage >= AllOff) {
            s_uploader.restore(state, view);
            m_bDirty = view.dirty;
            return CCTextureAtlas::drawNumberOfQuads(n, start);
        }

        Probe probe(s_stream);
        options.skipUnchanged = streamEnabled();
        options.stream = streamEnabled() && s_stream.active();
        auto plan = s_uploader.prepare(state, view, n, start, options);
        m_bDirty = view.dirty;
        if (plan.count == 0) return count(&Stats::draws, 1);
        auto original = m_pIndices;
        // 원본은 인덱스 버퍼를 쓰지만, 기기에 따라 이 배열을 직접 읽을 수도 있으므로 같은 내용을 가리키게 한다
        if (plan.indices) m_pIndices = const_cast<GLushort*>(plan.indices);
        CCTextureAtlas::drawNumberOfQuads(static_cast<unsigned int>(plan.count), static_cast<unsigned int>(plan.start));
        m_pIndices = original;
    }
};

class $modify(OptBatchNode, CCSpriteBatchNode) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCSpriteBatchNode::draw" }, cullEnabled() || multicoreEnabled());
        expectHooks(self, { "cocos2d::CCSpriteBatchNode::sortAllChildren" }, sortEnabled());
    }

    void draw() {
        if (!m_pobTextureAtlas || !m_pobTextureAtlas->getTotalQuads()) return CCSpriteBatchNode::draw();

        Batch batch;
        if (cullEnabled() && s_crashStage < AllOff && usesDefaultShader(this)) {
            batch = { m_pobTextureAtlas, cull::blendOf(m_blendFunc.src, m_blendFunc.dst) };
        }
        auto outer = std::exchange(s_batch, batch);
        if (multicoreEnabled() && s_multicoreBlocked.empty() && m_pChildren && m_pChildren->data
            && m_pChildren->data->num >= kMinParallelSprites) {
            this->drawMulticore(m_pChildren->data);
        }
        else {
            CCSpriteBatchNode::draw();
        }
        s_batch = outer;
    }

    // 원본 draw는 자식마다 updateTransform을 부른 뒤 아틀라스를 그린다. 자식끼리는 서로 다른 스프라이트와 서로 다른
    // 쿼드만 쓰므로 같은 함수를 여러 스레드에서 부르고, 원본은 자식이 없는 것처럼 보고 그리기만 하게 한다.
    void drawMulticore(ccArray* kids) {
        auto& tuner = s_multicore[kids->num >= kLargeBatch];
        Probe probe(tuner);
        if (!tuner.active()) return CCSpriteBatchNode::draw();

        s_crashFlag.set(CrashFlag::Inside);
        // 한 조각이 너무 작으면 나누는 비용이, 너무 크면 느린 코어를 기다리는 시간이 커진다
        pool().parallelFor(kids->num, std::clamp<std::size_t>(kids->num / 12, 48, 192), [kids](std::size_t begin, std::size_t end) {
            for (auto i = begin; i < end; ++i) static_cast<CCNode*>(kids->arr[i])->updateTransform();
        });
        s_crashFlag.set(CrashFlag::Idle);

        // 자식 목록을 비워도 원본이 정말 그리는지는 아틀라스 훅으로 확인한다. 확인할 수 없으면 원본에 다 맡긴다
        // (이미 계산해 두었으므로 다시 불러도 금방 끝난다).
        static bool s_observable = false;
        static bool s_canHideChildren = true;
        s_atlasDrawn = false;
        if (!s_observable || !s_canHideChildren) {
            CCSpriteBatchNode::draw();
            s_observable |= s_atlasDrawn;
            return;
        }
        auto num = std::exchange(kids->num, 0);
        CCSpriteBatchNode::draw();
        kids->num = num;
        if (!s_atlasDrawn) {
            s_canHideChildren = false;
            CCSpriteBatchNode::draw();
        }
    }

    // 오브젝트가 화면에 들어오면 원본은 삽입 정렬을 한다. 정렬 기준이 같은 목록을 미리 만들어 두면
    // 원본은 순서만 확인하고 끝난다. 결과 순서와 그 뒤의 처리는 원본이 정한다.
    void sortAllChildren() {
        bool skipped = m_bManualSortChildren && !m_bManualSortAllChildrenDirty;
        // 자식마다 배열 안의 번호를 기억하는 노드는 순서만 바꾸면 번호가 어긋나, 나중에 엉뚱한 자식이 지워질 수 있다
        bool indexed = getUseChildIndex();
        if (m_bReorderChildDirty && !skipped && !indexed && s_crashStage < GameDataOff && m_pChildren && m_pChildren->data && m_pChildren->data->num >= kMinQuads) {
            static NearlySorted<CCObject*> s_sorter;
            bool changed = s_sorter.sort(m_pChildren->data->arr, m_pChildren->data->num, [](CCObject* child) {
                auto node = static_cast<CCNode*>(child);
                return sortKey(node->getZOrder(), node->getOrderOfArrival());
            });
            count(&Stats::sorts, changed);
        }
        CCSpriteBatchNode::sortAllChildren();
    }
};

class $modify(OptSprite, CCSprite) {
    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCSprite::draw" }, cullEnabled());
    }

    // 단독 스프라이트는 하나하나가 드로우콜이고, 투명해도(페이드가 끝난 배경, 플래시 등) 원본은 전체 면적을 칠한다
    void draw() {
        auto const& quad = reinterpret_cast<cull::Quad const&>(m_sQuad);
        if (s_crashStage < AllOff && usesDefaultShader(this)
            && !cull::anyVisible(&quad, 1, currentFrustum(), cull::blendOf(m_sBlendFunc.src, m_sBlendFunc.dst))) {
            return count(&Stats::draws, 1);
        }
        CCSprite::draw();
    }
};

namespace {
    bool s_particlesDrawn = false;   // 파티클 그리기 훅이 실제로 불리는 것을 확인했다
    bool s_sendingParticles = false; // 미뤄 둔 전송을 하는 중
}

class $modify(OptParticles, CCParticleSystemQuad) {
    struct Fields {
        bool waiting = false; // 바뀐 파티클을 아직 보내지 않았다
    };

    static void onModify(auto& self) {
        expectHooks(self, { "cocos2d::CCParticleSystemQuad::postStep" }, streamEnabled());
        expectHooks(self, { "cocos2d::CCParticleSystemQuad::draw" }, cullEnabled() || streamEnabled());
    }

    // 파티클 묶음은 하나하나가 드로우콜이다. 모두 화면 밖이거나 투명하면 부르지 않는다.
    void draw() {
        s_particlesDrawn = true;
        if (cullEnabled() && s_crashStage < AllOff && m_pQuads && usesDefaultShader(this)) {
            // 이름이 같은 멤버가 두 클래스에 있고 원본이 어느 것을 개수로 쓰는지 알 수 없으므로 가장 큰 값까지 본다
            auto n = std::max({ CCParticleSystem::m_uParticleIdx, m_uParticleCount, static_cast<unsigned int>(m_uParticleIdx) });
            n = std::min(n, m_uTotalParticles);
            auto blend = cull::blendOf(m_tBlendFunc.src, m_tBlendFunc.dst);
            if (!cull::anyVisible(reinterpret_cast<cull::Quad const*>(m_pQuads), n, currentFrustum(), blend)) {
                return count(&Stats::draws, 1);
            }
        }
        if (auto fields = m_fields.self(); fields->waiting) {
            fields->waiting = false;
            s_sendingParticles = true;
            CCParticleSystemQuad::postStep(); // 아래 훅을 거쳐 원본이 보낸다
            s_sendingParticles = false;
        }
        CCParticleSystemQuad::draw();
    }

    // 원본은 움직일 때마다 모든 파티클을 GPU로 보낸다. 실제로 그릴 때까지 미루면 안 보이는 묶음은 보내지 않아도 된다.
    void postStep() {
        if (s_crashStage < AllOff) {
            if (s_particlesDrawn && !s_sendingParticles) {
                m_fields->waiting = true;
                return;
            }
            // 매 프레임 같은 버퍼를 덮어쓰므로 아틀라스와 같은 이유로 새 저장소를 먼저 받는다
            auto bytes = sizeof(m_pQuads[0]) * std::max(m_uTotalParticles, m_uAllocatedParticles);
            if (s_stream.active() && m_pBuffersVBO[0] && bytes && bytes <= s_uploader.budget) {
                s_uploader.budget -= bytes;
                glBindBuffer(GL_ARRAY_BUFFER, m_pBuffersVBO[0]);
                glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_STREAM_DRAW);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
            }
        }
        CCParticleSystemQuad::postStep();
    }
};

namespace {
    void setCrashStage(int stage) {
        s_crashStage = stage;
        Mod::get()->setSavedValue<int64_t>("crash-stage", stage);
        Mod::get()->setSavedValue<std::string>("crash-stage-version", Mod::get()->getVersion().toVString());
        // 다음에 또 튕겨도 남아 있도록 바로 저장한다
        if (auto saved = Mod::get()->saveData(); !saved) log::error("Could not save: {}", saved.unwrapErr());
    }

    void showLastExit([[maybe_unused]] bool wasInLevel) {
#ifdef GEODE_IS_ANDROID
        auto exit = android::readLastExit(JniHelper::getJavaVM());
        if (!exit) return;
        log::info(
            "Last exit: reason {}, status {}, importance {}, {} MB, in level: {}", exit->reason, exit->status,
            exit->importance, exit->memoryMb, wasInLevel
        );
        if (!wasInLevel || !exit->wasVisible()) return;

        std::string text;
        using Kind = android::LastExit::Kind;
        if (exit->kind == Kind::OutOfMemory) {
            text = "Android closed the game in a level, most likely because the phone ran <cr>out of memory</c>.\n"
                   "Try a lower <cy>Texture Quality</c> in the game's graphics options.";
        }
        else if (exit->kind == Kind::NotResponding) {
            text = "The game <cr>stopped responding</c> in a level and was closed by Android.";
        }
        else if (exit->kind == Kind::Crash) {
            if (s_crashStage == AllOn) {
                setCrashStage(GameDataOff);
                text = "The game <cr>crashed</c> in a level.\n<cy>Multi-Core Sprites</c>, <cy>Faster Layer Sorting</c>, "
                       "<cy>Faster Mod Hooks</c> and <cy>Faster Moving Objects</c> are now off.";
            }
            else if (s_crashStage == GameDataOff) {
                setCrashStage(AllOff);
                text = "The game <cr>crashed</c> in a level again.\nEverything in Render Optimizer that changes drawing "
                       "is now off.";
            }
            else {
                text = "The game <cr>crashed</c> in a level even with the drawing changes of Render Optimizer off, so "
                       "something else is probably the cause.";
            }
        }
        else return;
        text += fmt::format("\n<co>Code {}/{}, {} MB</c>", exit->reason, exit->status, exit->memoryMb);
        FLAlertLayer::create("Render Optimizer", text, "OK")->show();
#endif
    }
}

namespace gro::opt {
    bool setting(char const* key) {
        return Mod::get()->getSettingValue<bool>("optimize") && Mod::get()->getSettingValue<bool>(key);
    }

    bool crashed() { return s_crashStage >= GameDataOff; }

    void onGameLoaded() {
        if (!Mod::get()->getSettingValue<bool>("optimize")) return;

        // 모드를 업데이트하면 다시 모두 켜고 시작한다
        if (Mod::get()->getSavedValue<std::string>("crash-stage-version") == Mod::get()->getVersion().toVString()) {
            s_crashStage = static_cast<int>(Mod::get()->getSavedValue<int64_t>("crash-stage"));
        }
        s_levelFlag.open((Mod::get()->getSaveDir() / "level.flag").string());
        bool wasInLevel = s_levelFlag.blocked();
        s_levelFlag.set(CrashFlag::Idle);
        showLastExit(wasInLevel);
        if (s_crashStage >= AllOff) quality::disable("off after a crash");

        // 설정을 껐다 켜면 처음부터 다시 시도한다
        for (auto key : { "optimize", "opt-multicore", "opt-hooks", "opt-moves" }) {
            listenForSettingChanges<bool>(key, [](bool) {
                s_crashFlag.set(CrashFlag::Idle);
                setCrashStage(AllOn);
            });
        }

        hooks::onGameLoaded();
        if (!multicoreEnabled()) return;

        // 다른 모드가 이 함수들을 후킹하면 그 모드의 코드가 여러 스레드에서 동시에 돌게 된다
        for (auto mod : Loader::get()->getAllMods()) {
            if (mod == Mod::get()) continue;
            for (auto hook : mod->getHooks()) {
                auto name = hook->getDisplayName();
                bool unsafe = name.ends_with("::updateTransform") || name.ends_with("::updateQuad")
                    || name.find("::nodeToParentTransform") != std::string_view::npos;
                if (unsafe && hook->isEnabled()) s_multicoreBlocked = fmt::format("not safe with {}", mod->getID());
            }
        }

        s_crashFlag.open((Mod::get()->getSaveDir() / "multicore.flag").string());
        if (s_crashFlag.blocked()) {
            s_multicoreBlocked = "crashed before";
            Notification::create("Multi-Core Sprites is off: it crashed last time", NotificationIcon::Warning, 4)->show();
        }
        if (s_crashStage >= GameDataOff) s_multicoreBlocked = "off after a crash";
        if (!s_multicoreBlocked.empty()) log::warn("Multi-Core Sprites is off: {}", s_multicoreBlocked);
    }

    void onLevelLoaded() {
        s_stream.restart();
        for (auto& tuner : s_multicore) tuner.restart();
        for (auto& [atlas, state] : s_atlases) state.freeCopy();
        s_total = {};
        hooks::onLevelLoaded();
        moves::onLevelLoaded();
    }

    void endFrame() {
        s_defaultShader = nullptr;
        s_uploader.budget = kStreamBudget;
        count(&Stats::frames, 1);
        auto saved = std::exchange(s_uploader.saved, {});
        count(&Stats::quads, saved.quads);
        count(&Stats::skipped, saved.hidden);
        count(&Stats::sent, saved.sentBytes);
        count(&Stats::unchanged, saved.unchangedBytes);
        static bool s_inLevel = false;
        if (bool inLevel = PlayLayer::get() != nullptr; inLevel != s_inLevel) {
            s_inLevel = inLevel;
            s_levelFlag.set(inLevel ? CrashFlag::Inside : CrashFlag::Idle);
        }
        // "small"은 Windows 헤더가 char로 바꿔 버리는 단어라 변수 이름으로 쓸 수 없다
        auto& [few, many] = s_multicore;
        bool multicore = multicoreEnabled() && s_multicoreBlocked.empty();
        moves::endFrame(!s_stream.probing() && !few.probing() && !many.probing());
        if (streamEnabled()) s_stream.endFrame(!moves::probing() && !few.probing() && !many.probing());
        if (multicore) {
            many.endFrame(!moves::probing() && !s_stream.probing() && !few.probing());
            few.endFrame(!moves::probing() && !s_stream.probing() && !many.probing());
        }
        hooks::onFrame();
    }

    void reportWork([[maybe_unused]] double cpuMs) {
#ifdef GEODE_IS_ANDROID
        if (threadsEnabled()) {
            static int s_tid = 0;
            if (int tid = gettid(); tid != s_tid) { // 게임으로 돌아올 때 GL 스레드가 바뀔 수 있다
                s_tid = tid;
                android::preferFastCores();
            }
        }
        if (perfHintEnabled()) perfHint().report(cpuMs, CCDirector::get()->getAnimationInterval() * 1000);
#endif
    }

    bool anyEnabled() {
        return cullEnabled() || streamEnabled() || multicoreEnabled() || sortEnabled() || threadsEnabled()
            || perfHintEnabled() || hooks::enabled() || moves::enabled();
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
        auto n = static_cast<double>(std::max<std::uint64_t>(s_total.frames, 1));
        auto out = matjson::Value::object();
        auto cull = matjson::Value::object();
        cull["enabled"] = cullEnabled();
        cull["quads"] = static_cast<double>(s_total.quads) / n;
        cull["skipped_quads"] = static_cast<double>(s_total.skipped) / n;
        cull["skipped_draw_calls"] = static_cast<double>(s_total.draws) / n;
        out["skip_invisible"] = cull;
        out["stream_upload"] = tuned(streamEnabled(), s_stream);
        out["uploaded_kb"] = static_cast<double>(s_total.sent) / 1024 / n;
        out["unchanged_kb"] = static_cast<double>(s_total.unchanged) / 1024 / n;
        out["multicore_sprites"] = matjson::Value::object();
        out["multicore_sprites"]["small"] = tuned(multicoreEnabled(), s_multicore[0]);
        out["multicore_sprites"]["large"] = tuned(multicoreEnabled(), s_multicore[1]);
        out["multicore_sprites"]["blocked"] = s_multicoreBlocked;
        auto sort = matjson::Value::object();
        sort["enabled"] = sortEnabled();
        sort["sorts"] = static_cast<double>(s_total.sorts) / n;
        out["fast_sort"] = sort;
        out["mod_hooks"] = hooks::toJson();
        out["moving_objects"] = moves::toJson();
        out["crash_stage"] = s_crashStage;
#ifdef GEODE_IS_ANDROID
        out["fast_cores"] = threadsEnabled() ? static_cast<int>(android::fastCores().size()) : 0;
        out["perf_hint"] = perfHintEnabled() && perfHint().working();
        auto memory = android::readMemory();
        out["game_memory_mb"] = memory.gameMb;
        out["free_memory_mb"] = memory.freeMb;
#endif
        return out;
    }

    std::string summary() {
        auto state = [](bool enabled, AbTuner const& t) -> std::string {
            if (!enabled) return "off";
            if (!t.decided()) return "measuring";
            return fmt::format("{} ({:.2f} -> {:.2f} ms)", t.chosen() ? "in use" : "not faster", t.offMs(), t.onMs());
        };
        auto w = std::exchange(s_window, {});
        auto n = static_cast<double>(std::max<std::uint64_t>(w.frames, 1));
        std::string out;
        if (cullEnabled()) {
            out += fmt::format(
                "skipped {:.0f} of {:.0f} batch quads, {:.0f} draw calls\n", static_cast<double>(w.skipped) / n,
                static_cast<double>(w.quads) / n, static_cast<double>(w.draws) / n
            );
        }
        out += fmt::format(
            "sent {:.0f} KB, unchanged {:.0f} KB | new buffers {}\n", static_cast<double>(w.sent) / 1024 / n,
            static_cast<double>(w.unchanged) / 1024 / n, state(streamEnabled(), s_stream)
        );
        if (!s_multicoreBlocked.empty()) out += fmt::format("multi-core {}\n", s_multicoreBlocked);
        else {
            out += fmt::format(
                "multi-core: small {} | large {}\n", state(multicoreEnabled(), s_multicore[0]),
                state(multicoreEnabled(), s_multicore[1])
            );
        }
        out += hooks::summary() + moves::summary();
        if (s_crashStage != AllOn) {
            out += s_crashStage >= AllOff ? "drawing changes are off after a crash\n" : "safe mode after a crash\n";
        }
#ifdef GEODE_IS_ANDROID
        auto memory = android::readMemory();
        out += fmt::format("memory: game {} MB, free {} MB\n", memory.gameMb, memory.freeMb);
#endif
        return out;
    }
}
