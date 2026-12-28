#include "Session.hpp"

#include "CpuReport.hpp"
#include "Optimizer.hpp"
#include "Quality.hpp"

#include <Geode/loader/GameEvent.hpp>
#include <Geode/ui/OverlayManager.hpp>
#include <Geode/utils/file.hpp>
#include <algorithm>
#include <ctime>
#include <matjson/std.hpp>

using namespace geode::prelude;

namespace gro {
    namespace {
        constexpr std::size_t kMaxFailedRuns = 10;
        constexpr double kOverlayPeriodMs = 500;

        void notify(std::string const& text, NotificationIcon icon) {
            log::info("{}", text);
            Notification::create(text, icon, 1.5f)->show();
        }

#ifdef GEODE_IS_WINDOWS
        // 드라이버가 알려주는 실제 swap interval. 알 수 없으면 -1.
        int swapInterval() {
            using Fn = int(WINAPI*)();
            auto fn = reinterpret_cast<Fn>(wglGetProcAddress("wglGetSwapIntervalEXT"));
            return fn ? fn() : -1;
        }
#endif

        std::string glString(GLenum name) {
            auto s = reinterpret_cast<char const*>(glGetString(name));
            return s ? s : "";
        }

        char const* bottleneck(double frameMs, double lagMs) {
            if (lagMs < frameMs * 0.25) return "CPU";
            if (lagMs > frameMs * 0.75) return "GPU";
            return "mixed";
        }

        matjson::Value totalsToJson(Totals const& t) {
            auto n = static_cast<double>(std::max<std::uint64_t>(t.frames, 1));
            auto out = matjson::Value::object();
            out["frame_ms"] = t.frameMs / n;
            out["swap_ms"] = t.swapMs / n;
            out["cpu_ms"] = (t.frameMs - t.swapMs) / n; // 드라이버 안에서 기다린 시간도 들어갈 수 있다
            if (!Session::profiling()) return out;

            if (t.gpuFrames) {
                auto g = static_cast<double>(t.gpuFrames);
                out["gpu_span_ms"] = t.gpuSpanMs / g;
                out["gpu_lag_ms"] = t.gpuLagMs / g;
                out["bottleneck"] = bottleneck(t.frameMs / n, t.gpuLagMs / g);
            }
            if (glcount::drawCallsAvailable()) {
                out["draw_calls"] = static_cast<double>(t.gl.drawCalls) / n;
                out["vertices"] = static_cast<double>(t.gl.vertices) / n;
            }
            out["texture_binds"] = static_cast<double>(t.gl.textureBinds) / n;
            out["program_binds"] = static_cast<double>(t.gl.programBinds) / n;
            out["buffer_uploads"] = static_cast<double>(t.gl.uploads) / n;
            out["upload_bytes"] = static_cast<double>(t.gl.uploadBytes) / n;
            out["active_objects"] = t.activeObjects / n;
            out["quads"] = static_cast<double>(t.quads) / n;

            auto scopes = matjson::Value::object();
            for (std::size_t i = 0; i < kScopeCount; ++i) {
                auto const& s = t.scopes[i];
                auto entry = matjson::Value::object();
                entry["exclusive_ms"] = s.exclusiveMs / n;
                entry["inclusive_ms"] = s.inclusiveMs / n;
                entry["calls"] = static_cast<double>(s.calls) / n;
                scopes[kScopeNames[i]] = entry;
            }
            out["scopes"] = scopes;
            return out;
        }

        void accumulate(Totals& t, double frameMs, double swapMs) {
            ++t.frames;
            t.frameMs += frameMs;
            t.swapMs += swapMs;
        }

        void accumulateProfile(
            Totals& t, ScopeTable const& scopes, std::uint64_t quads, GLFrame const& gl,
            std::optional<GpuSample> const& gpu
        ) {
            t.quads += quads;
            for (std::size_t i = 0; i < kScopeCount; ++i) {
                t.scopes[i].inclusiveMs += scopes[i].inclusiveMs;
                t.scopes[i].exclusiveMs += scopes[i].exclusiveMs;
                t.scopes[i].calls += scopes[i].calls;
            }
            t.gl.drawCalls += gl.drawCalls;
            t.gl.vertices += gl.vertices;
            t.gl.textureBinds += gl.textureBinds;
            t.gl.programBinds += gl.programBinds;
            t.gl.uploads += gl.uploads;
            t.gl.uploadBytes += gl.uploadBytes;
            if (gpu) {
                t.gpuSpanMs += gpu->spanMs;
                t.gpuLagMs += gpu->lagMs;
                ++t.gpuFrames;
            }
            if (auto pl = PlayLayer::get()) t.activeObjects += pl->m_activeObjectsCount;
        }
    }

    Session& Session::get() {
        static Session instance;
        return instance;
    }

    bool Session::profiling() {
        static bool const enabled = Mod::get()->getSettingValue<bool>("profile-mode");
        return enabled;
    }

    void Session::reportMissingHook(std::string_view name) {
        log::error("Hook not found in bindings: {}", name);
        m_missingHooks.emplace_back(name);
    }

    void Session::onGameLoaded() {
        log::info("GL {} | {} | {}", glString(GL_VERSION), glString(GL_VENDOR), glString(GL_RENDERER));
        quality::onGameLoaded();
        opt::onGameLoaded();
        if (profiling()) {
            glcount::install();
            if (!m_gpu.init()) log::warn("GPU timer queries are not available");
        }
        // 텍스처를 다시 읽으면(해상도·품질 변경) 라벨의 폰트 텍스처가 무효가 되므로 새로 만든다.
        GameEvent(GameEventType::TexturesLoaded).listen([this] {
            if (m_overlay) {
                toggleOverlay();
                toggleOverlay();
            }
        }).leak();
    }

    void Session::beginGpu() {
        if (profiling()) m_gpu.beginFrame();
    }

    void Session::endGpu() {
        if (profiling()) m_gpu.endFrame();
    }

    void Session::onFrame(double swapMs) {
        auto now = Clock::now();
        double frameMs = std::chrono::duration<double, std::milli>(now - m_lastPresent).count();
        bool first = m_lastPresent == Clock::time_point {};
        m_lastPresent = now;
        if (!first) {
            opt::reportWork(frameMs - swapMs);
            cpu::onFrame(frameMs, frameMs - swapMs);
        }

        ScopeTable scopes {};
        std::uint64_t quads = 0;
        GLFrame gl;
        std::optional<GpuSample> gpu;
        if (profiling()) {
            scopes = Profiler::get().takeFrame();
            quads = Profiler::get().takeQuads();
            gl = glcount::takeFrame();
            gpu = m_gpu.poll();
        }

        auto pl = PlayLayer::get();
        if (!first && pl && (m_state == State::Seek || m_state == State::Recording)) {
            double t = pl->m_gameState.m_levelTime - m_levelTimeAtReset;
            if (m_state == State::Recording) {
                m_run.frameMs.push_back(frameMs);
                accumulate(m_run.totals, frameMs, swapMs);
                if (profiling()) accumulateProfile(m_run.totals, scopes, quads, gl, gpu);
                if (t >= m_segmentStart + m_segmentLength) endRun("ok", true);
            }
            else if (t >= m_segmentStart) {
                m_state = State::Recording; // 이 프레임은 구간 앞에서 시작됐으므로 다음 프레임부터 기록
            }
        }

        // 오버레이는 그 자체가 드로우콜이므로 기록 중에는 숨긴다.
        if (m_overlay && !first) {
            bool show = m_state == State::Idle;
            m_label->setVisible(show);
            if (show) {
                accumulate(m_live, frameMs, swapMs);
                if (profiling()) accumulateProfile(m_live, scopes, quads, gl, gpu);
                if (m_live.frameMs >= kOverlayPeriodMs) updateOverlay();
            }
        }

        opt::endFrame();
    }

    // ---- 벤치마크 진행 ----

    void Session::toggleBenchmark() {
        if (m_state != State::Idle) return stop("cancelled");
        auto pl = PlayLayer::get();
        if (pl && pl->m_isPaused) return notify("Unpause first", NotificationIcon::Error);
        if (start()) requestReset();
    }

    bool Session::toggleBenchmarkFromPause() {
        if (m_state == State::Idle) return start();
        stop("cancelled");
        return false;
    }

    bool Session::start() {
        auto pl = PlayLayer::get();
        if (!pl) {
            notify("Open a level first", NotificationIcon::Error);
            return false;
        }
        // 연습 모드의 재시작은 체크포인트로 가므로 매번 같은 구간이 되지 않는다.
        if (pl->m_isPracticeMode) {
            notify("Turn off practice mode first", NotificationIcon::Error);
            return false;
        }

        auto mod = Mod::get();
        m_segmentStart = mod->getSettingValue<double>("bench-start");
        m_segmentLength = mod->getSettingValue<double>("bench-length");
        m_targetRuns = static_cast<std::size_t>(mod->getSettingValue<int64_t>("bench-runs"));
        m_runs.clear();
        m_state = State::WaitReset;
        notify("Benchmark started", NotificationIcon::Info);
        return true;
    }

    // 키 입력이나 프레임 처리 도중에 레벨을 재시작하지 않도록 다음 업데이트로 미룬다.
    void Session::requestReset() {
        queueInMainThread([this] {
            auto pl = PlayLayer::get();
            if (m_state == State::WaitReset && pl && !pl->m_isPaused) pl->resetLevel();
        });
    }

    void Session::onLevelReset() {
        if (m_state == State::Idle) return;
        m_run = {};
        m_run.frameMs.reserve(1 << 18); // 기록 중 재할당으로 끊기지 않게 한다
        m_levelTimeAtReset = PlayLayer::get() ? PlayLayer::get()->m_gameState.m_levelTime : 0;
        m_state = State::Seek;
    }

    void Session::endRun(std::string_view result, bool valid) {
        m_run.result = result;
        m_run.valid = valid;
        m_run.intervalMs = CCDirector::get()->getAnimationInterval() * 1000;
        m_run.frameMs.shrink_to_fit();
        auto s = computeStats(m_run.frameMs);
        log::info("Run {}: {} | avg {:.1f} FPS | 1% low {:.1f} FPS", m_runs.size() + 1, result, s.avgFps, s.low1Fps);
        m_runs.push_back(std::move(m_run));
        m_run = {};
        m_state = State::WaitReset;

        auto validRuns = static_cast<std::size_t>(std::ranges::count_if(m_runs, &Run::valid));
        if (validRuns >= m_targetRuns) stop("finished");
        else if (m_runs.size() - validRuns >= kMaxFailedRuns) stop("too many failed runs");
        else if (result == "ok") requestReset();
        // 그 외(사망, 일시정지, 클리어)에는 게임이나 플레이어가 재시작하면 이어서 진행한다.
    }

    void Session::onPlayerDied() {
        if (m_state == State::Recording || m_state == State::Seek) endRun("died", false);
    }
    void Session::onPause() {
        cpu::saveReport();
        if (m_state == State::Recording || m_state == State::Seek) endRun("paused", false);
    }
    void Session::onLevelComplete() {
        cpu::saveReport();
        // 구간이 레벨 끝을 넘으면 매 실행이 같은 지점(클리어)에서 끝나므로 유효하다.
        if (m_state == State::Recording) endRun("level_complete", true);
        else if (m_state == State::Seek) endRun("level_complete_before_segment", false);
    }
    void Session::onQuit() {
        cpu::saveReport();
        if (m_state != State::Idle) stop("level closed");
    }

    void Session::stop(std::string_view reason) {
        m_state = State::Idle;
        m_live = {};
        if (m_runs.empty()) {
            notify(fmt::format("Benchmark {}", reason), NotificationIcon::Warning);
        }
        else {
            save(reason);
        }
        m_runs.clear();
        m_runs.shrink_to_fit();
        m_run = {};
    }

    void Session::save(std::string_view reason) {
        auto root = matjson::Value::object();
        auto runs = matjson::Value::array();
        std::string csv = "run,frame,frame_ms\n";
        std::vector<double> avg, low1, low01, cpu;
        bool capped = false;

        for (std::size_t i = 0; i < m_runs.size(); ++i) {
            auto const& run = m_runs[i];
            auto s = computeStats(run.frameMs);
            auto entry = matjson::Value::object();
            entry["result"] = run.result;
            entry["valid"] = run.valid;
            entry["frames"] = s.frames;
            entry["seconds"] = s.seconds;
            entry["avg_fps"] = s.avgFps;
            entry["low_1pct_fps"] = s.low1Fps;
            entry["low_01pct_fps"] = s.low01Fps;
            entry["median_ms"] = s.medianMs;
            entry["p99_ms"] = s.p99Ms;
            entry["max_ms"] = s.maxMs;
            entry["fps_limit"] = run.intervalMs > 0 ? 1000 / run.intervalMs : 0;
            entry["average"] = totalsToJson(run.totals);
            runs.push(entry);
            for (std::size_t f = 0; f < run.frameMs.size(); ++f) {
                fmt::format_to(std::back_inserter(csv), "{},{},{:.4f}\n", i + 1, f, run.frameMs[f]);
            }
            if (run.valid) {
                avg.push_back(s.avgFps);
                low1.push_back(s.low1Fps);
                low01.push_back(s.low01Fps);
                cpu.push_back((run.totals.frameMs - run.totals.swapMs) / static_cast<double>(run.totals.frames));
                capped |= s.medianMs <= run.intervalMs * 1.05;
            }
        }

        auto env = matjson::Value::object();
        auto warnings = matjson::Value::array();
#ifdef GEODE_IS_WINDOWS
        int interval = swapInterval();
        auto app = CCApplication::sharedApplication();
        env["platform"] = "windows";
        env["swap_interval"] = interval;
        env["gl_43"] = glString(GL_VERSION) >= "4.3";
        env["fullscreen"] = app->getFullscreen();
        env["gl_finish"] = CCEGLView::get()->m_bShouldCallGLFinish;
        if (interval > 0 || app->getVerticalSyncEnabled()) warnings.push("vsync is on");
        if (CCEGLView::get()->m_bShouldCallGLFinish) warnings.push("the game waits for the GPU every frame (glFinish)");
#else
        env["platform"] = GEODE_PLATFORM_NAME;
        // 안드로이드는 화면 주사율을 넘을 수 없으므로 FPS 배수로 비교할 수 없다
        warnings.push("FPS is limited by the display, compare cpu_ms instead");
#endif
        if (capped) warnings.push("frame rate reached the game's FPS limit");
        if (avg.size() < 3) warnings.push("fewer than 3 valid runs");
        if (profiling()) warnings.push("profile mode is on");
        if (quality::particles() < 100) {
            warnings.push("fewer particles are shown, do not compare with the original");
        }
        if (!m_missingHooks.empty()) warnings.push("some hooks are missing");

        env["mod"] = Mod::get()->getVersion().toVString();
        env["geode"] = Loader::get()->getVersion().toVString();
        env["gd"] = Loader::get()->getGameVersion();
        env["gl_version"] = glString(GL_VERSION);
        env["gl_renderer"] = glString(GL_RENDERER);
        auto frameSize = CCEGLView::get()->getFrameSize();
        env["width"] = frameSize.width;
        env["height"] = frameSize.height;
        env["gl_counters"] = glcount::status();
        env["missing_hooks"] = m_missingHooks;
        auto mods = matjson::Value::array();
        for (auto mod : Loader::get()->getAllMods()) {
            if (mod->isLoaded()) mods.push(fmt::format("{} {}", mod->getID(), mod->getVersion().toVString()));
        }
        env["loaded_mods"] = mods;

        root["renderer"] = opt::anyEnabled() ? "optimized" : "vanilla";
        root["optimizations"] = opt::toJson();
        root["particle_amount_pct"] = quality::particles();
        root["mode"] = profiling() ? "profile" : "benchmark";
        root["finished"] = reason;
        root["comparable"] = warnings.size() == 0;
        root["warnings"] = warnings;
        root["segment_start_s"] = m_segmentStart;
        root["segment_length_s"] = m_segmentLength;
        if (auto pl = PlayLayer::get()) {
            auto level = matjson::Value::object();
            level["name"] = std::string(pl->m_level->m_levelName);
            level["id"] = pl->m_level->m_levelID.value();
            level["objects"] = pl->m_objects ? static_cast<int>(pl->m_objects->count()) : 0;
            level["low_detail"] = pl->m_level->m_lowDetailModeToggled;
            root["level"] = level;
        }
        root["environment"] = env;
        auto summary = matjson::Value::object(); // 유효한 실행들의 중앙값
        summary["cpu_ms"] = median(cpu);
        summary["avg_fps"] = median(avg);
        summary["low_1pct_fps"] = median(low1);
        summary["low_01pct_fps"] = median(low01);
        root["summary"] = summary;
        root["runs"] = runs;

        auto dir = Mod::get()->getSaveDir() / "bench";
        auto name = fmt::format("{:%Y%m%d-%H%M%S}", geode::localtime(std::time(nullptr)));
        auto saved = file::createDirectoryAll(dir);
        if (saved) saved = file::writeString(dir / (name + ".json"), root.dump());
        if (saved) saved = file::writeString(dir / (name + ".csv"), csv);
        if (!saved) {
            log::error("Could not save benchmark: {}", saved.unwrapErr());
            return notify("Benchmark could not be saved", NotificationIcon::Error);
        }
        log::info("Benchmark saved to {}", (dir / (name + ".json")).string());
        for (std::size_t i = 0; i < warnings.size(); ++i) {
            log::warn("Benchmark warning: {}", warnings[i].asString().unwrapOr(""));
        }
        notify(
            fmt::format(
                "Benchmark {}: avg {:.1f}, 1% low {:.1f}{}", reason, median(avg), median(low1),
                warnings.size() ? " (see log)" : ""
            ),
            warnings.size() ? NotificationIcon::Warning : NotificationIcon::Success
        );
    }

    // ---- 오버레이 ----

    void Session::toggleOverlay() {
        m_overlay = !m_overlay;
        if (m_label) m_label->removeFromParent();
        m_label = nullptr;
        m_live = {};
        cpu::setActive(m_overlay);
        if (!m_overlay) return;
        m_label = CCLabelBMFont::create("", "chatFont.fnt");
        m_label->setAnchorPoint({ 0, 1 });
        OverlayManager::get()->addChild(m_label);
    }

    void Session::updateOverlay() {
        auto n = static_cast<double>(m_live.frames);
        double frame = m_live.frameMs / n;
        double cpu = (m_live.frameMs - m_live.swapMs) / n;
        // 화면 교체를 오래 기다리면 GPU가 밀린 것이고, 그렇지 않으면 CPU가 늦은 것이다. 정확한 값은 프로파일 모드로 잰다.
        auto limit = CCDirector::get()->getAnimationInterval() * 1000;
        char const* verdict = frame <= limit * 1.1 ? "at the FPS limit" : cpu >= frame * 0.6 ? "CPU is slow" : "GPU is slow";
        auto text = fmt::format(
            "{:.0f} FPS | frame {:.1f} ms | cpu {:.1f} | wait {:.1f} -> {}\n", 1000 / frame, frame, cpu,
            m_live.swapMs / n, verdict
        );
        text += cpu::summary();
        if (opt::anyEnabled()) text += opt::summary();
        else text += "optimizations are off\n";
        text += quality::summary();
        if (profiling()) {
            auto out = std::back_inserter(text);
            if (m_live.gpuFrames) {
                auto g = static_cast<double>(m_live.gpuFrames);
                double lag = m_live.gpuLagMs / g;
                fmt::format_to(
                    out, "gpu span {:.2f} ms | lag {:.2f} ms -> {}\n", m_live.gpuSpanMs / g, lag, bottleneck(frame, lag)
                );
            }
            fmt::format_to(
                out, "draws {} | verts {:.0f} | upload {:.0f} KB\n",
                glcount::drawCallsAvailable() ? fmt::format("{:.0f}", m_live.gl.drawCalls / n) : "n/a",
                m_live.gl.vertices / n, m_live.gl.uploadBytes / n / 1024
            );
            fmt::format_to(out, "active {:.0f} | quads {:.0f}\n", m_live.activeObjects / n, m_live.quads / n);

            std::array<std::size_t, kScopeCount> order;
            std::iota(order.begin(), order.end(), std::size_t { 0 });
            std::ranges::sort(order, std::greater {}, [&](auto i) { return m_live.scopes[i].exclusiveMs; });
            for (std::size_t i = 0; i < 10; ++i) {
                auto const& s = m_live.scopes[order[i]];
                fmt::format_to(
                    out, "{:6.2f} ms {:6.0f}x  {}\n", s.exclusiveMs / n, static_cast<double>(s.calls) / n,
                    kScopeNames[order[i]]
                );
            }
        }
        m_label->setString(text.c_str());
        // 왼쪽 위 구석은 다른 모드가 FPS를 적는 자리라서 한 줄 비워 둔다. 길어지면 화면에 들어가게 줄인다.
        auto top = CCDirector::get()->getWinSize().height - 16;
        m_label->setPosition({ 4, top });
        m_label->setScale(std::min(0.45f, top / m_label->getContentSize().height));
        m_live = {};
    }
}
