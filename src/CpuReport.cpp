#include "CpuReport.hpp"

#ifdef GEODE_IS_ANDROID

#include "AndroidSystem.hpp"
#include "CodeDump.hpp"
#include "CpuProfile.hpp"
#include "ModHooks.hpp"
#include "Optimizer.hpp"
#include "Quality.hpp"
#include "Sampler.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/file.hpp>
#include <sys/system_properties.h>
#include <sys/utsname.h>
#include <algorithm>
#include <map>
#include <optional>
#include <unordered_set>

using namespace geode::prelude;

namespace gro::cpu {
    namespace {
        constexpr std::uint64_t kMinSamples = 1000;      // 이보다 적으면 비율이 크게 흔들린다
        constexpr std::size_t kMaxCode = 600 * 1024;     // 보고서에 적을 기계어의 양
        constexpr double kMinCodePercent = 0.15;

        // 게임이 스스로 세는 값. 프레임이 끝날 때의 값을 평균 낸다.
        struct Counter {
            char const* name;
            int GJBaseGameLayer::* field;
        };
        constexpr Counter kCounters[] = {
            { "active", &GJBaseGameLayer::m_activeObjectsCount },
            { "moved", &GJBaseGameLayer::m_movedCount },
            { "moved_display", &GJBaseGameLayer::m_movedCountDisplay },
            { "rotated", &GJBaseGameLayer::m_rotatedCount },
            { "rotated_display", &GJBaseGameLayer::m_rotatedCountDisplay },
            { "scaled", &GJBaseGameLayer::m_scaledCount },
            { "scaled_display", &GJBaseGameLayer::m_scaledCountDisplay },
            { "followed", &GJBaseGameLayer::m_followedCount },
            { "followed_display", &GJBaseGameLayer::m_followedCountDisplay },
            { "area_moved", &GJBaseGameLayer::m_areaMovedCount },
            { "area_moved_total", &GJBaseGameLayer::m_areaMovedCountTotal },
            { "area_moved_total_display", &GJBaseGameLayer::m_areaMovedCountTotalDisplay },
            { "area_scaled_total_display", &GJBaseGameLayer::m_areaScaledCountTotalDisplay },
            { "area_rotated_total_display", &GJBaseGameLayer::m_areaRotatedCountTotalDisplay },
            { "area_color_total_display", &GJBaseGameLayer::m_areaColorCountTotalDisplay },
            { "area_objects", &GJBaseGameLayer::m_areaObjectsCount },
            { "processed_area_objects", &GJBaseGameLayer::m_processedAreaObjectsCount },
            { "disabled_objects", &GJBaseGameLayer::m_disabledObjectsCount },
            { "solid_objects", &GJBaseGameLayer::m_solidCollisionObjectsCount },
            { "hazard_objects", &GJBaseGameLayer::m_hazardCollisionObjectsCount },
        };

        struct Totals {
            std::uint64_t frames = 0;
            double frameMs = 0, workMs = 0;
            double levelSeconds = 0;
            std::array<std::uint32_t, 12> histogram {}; // 10ms 단위의 CPU 시간
            std::array<double, std::size(kCounters)> counters {};
            double moveActions = 0, rotateActions = 0, transformActions = 0, followActions = 0, pulses = 0;
        };

        bool s_active = false;
        std::optional<CpuProfile> s_profile;
        Totals s_totals;
        double s_lastLevelTime = 0;
        std::uint64_t s_savedSamples = 0;

        Sampler& sampler() {
            static auto* instance = new Sampler; // 늦게 온 신호가 접근할 수 있으므로 해제하지 않는다
            return *instance;
        }

        void collect() {
            sampler().drain([](auto frames, int core) { s_profile->add(frames, core); });
        }

        void clear() {
            collect();
            s_profile->clear();
            std::vector<CpuProfile::Hook> hooked;
            for (auto& h : hooks::list()) hooked.push_back({ h.begin, h.end, fmt::format("{} ({})", h.function, h.mods) });
            s_profile->setHooks(std::move(hooked));
            s_totals = {};
            s_lastLevelTime = 0;
            s_savedSamples = 0;
        }

        std::string property(char const* name) {
            char value[PROP_VALUE_MAX] = "";
            __system_property_get(name, value);
            return value;
        }

        std::string glString(GLenum name) {
            auto s = reinterpret_cast<char const*>(glGetString(name));
            return s ? s : "";
        }

        void writeDevice(std::string& out) {
            utsname kernel {};
            uname(&kernel);
            auto put = std::back_inserter(out);
            fmt::format_to(
                put, "device {} | soc {} {} | platform {} | android {} sdk {} | kernel {} {}\n",
                property("ro.product.model"), property("ro.soc.manufacturer"), property("ro.soc.model"),
                property("ro.board.platform"), property("ro.build.version.release"), property("ro.build.version.sdk"),
                kernel.release, kernel.machine
            );
            for (auto const& core : android::cores()) {
                fmt::format_to(
                    put, "core {} max {} limit {} now {} capacity {} samples {:.1f}%\n", core.id, core.maxKhz,
                    android::coreNumber(core.id, "cpufreq/scaling_max_freq"),
                    android::coreNumber(core.id, "cpufreq/scaling_cur_freq"),
                    android::coreNumber(core.id, "cpu_capacity"),
                    s_profile->percent(s_profile->cpus()[static_cast<std::size_t>(core.id)])
                );
            }
            for (int index = 0; index < 4; ++index) {
                fmt::format_to(put, "cache {}:", index);
                for (auto const& core : android::cores()) {
                    fmt::format_to(put, " {}", android::coreInfo(core.id, fmt::format("cache/index{}/size", index)));
                }
                out += '\n';
            }
            fmt::format_to(
                put, "page {} | huge pages {}\n", sysconf(_SC_PAGESIZE),
                android::readLine("/sys/kernel/mm/transparent_hugepage/enabled")
            );
            auto size = CCEGLView::get()->getFrameSize();
            fmt::format_to(
                put, "gl {} | {} | {}x{} | interval {:.2f} ms\n", glString(GL_RENDERER), glString(GL_VERSION), size.width,
                size.height, CCDirector::get()->getAnimationInterval() * 1000
            );
        }

        void writeLevel(std::string& out) {
            auto put = std::back_inserter(out);
            if (auto pl = PlayLayer::get()) {
                fmt::format_to(
                    put, "level {} | objects {} | low detail {} | platformer {}\n", pl->m_level->m_levelID.value(),
                    pl->m_objects ? pl->m_objects->count() : 0, pl->m_level->m_lowDetailModeToggled, pl->m_isPlatformer
                );
                fmt::format_to(put, "sections {} | groups {}", pl->m_sections.size(), pl->m_groups.size());
                auto countObjects = [](auto const& groups) {
                    std::size_t used = 0, objects = 0;
                    for (auto group : groups) {
                        if (!group || !group->count()) continue;
                        ++used;
                        objects += group->count();
                    }
                    return fmt::format("{} with {} objects", used, objects);
                };
                fmt::format_to(
                    put, " | used {} | static {} | optimized {}\n", countObjects(pl->m_groups),
                    countObjects(pl->m_staticGroups), countObjects(pl->m_optimizedGroups)
                );
            }
            auto const& t = s_totals;
            auto n = static_cast<double>(std::max<std::uint64_t>(t.frames, 1));
            fmt::format_to(
                put, "frames {} | frame {:.2f} ms | work {:.2f} ms | steps per frame {:.2f}\nwork histogram (10 ms):", t.frames,
                t.frameMs / n, t.workMs / n, t.levelSeconds * 240 / n
            );
            for (auto h : t.histogram) fmt::format_to(put, " {}", h);
            out += "\nper frame:";
            for (std::size_t i = 0; i < std::size(kCounters); ++i) {
                fmt::format_to(put, " {} {:.1f}", kCounters[i].name, t.counters[i] / n);
            }
            fmt::format_to(
                put, "\nactions: move {:.1f} rotate {:.1f} transform {:.1f} follow {:.1f} pulse {:.1f}\n", t.moveActions / n,
                t.rotateActions / n, t.transformActions / n, t.followActions / n, t.pulses / n
            );
            auto memory = android::readMemory();
            fmt::format_to(put, "memory: game {} MB, free {} MB\n", memory.gameMb, memory.freeMb);
        }

        void writeRows(std::string& out, char const* title, std::vector<CpuProfile::Row> const& rows) {
            auto put = std::back_inserter(out);
            fmt::format_to(put, "\n[{}]\n", title);
            for (auto r : rows) {
                if (s_profile->percent(r.count) < 0.05) break;
                fmt::format_to(put, "{:6.2f}% {}\n", s_profile->percent(r.count), s_profile->symbols().name(r.function));
            }
        }

        // 시간이 많이 드는 게임 함수와, 그 함수들이 바로 부르는 함수의 기계어
        void writeCode(std::string& out) {
            auto& symbols = s_profile->symbols();
            CodeDump dump(symbols);
            std::map<int, std::vector<std::pair<std::uintptr_t, std::uint32_t>>> hot;
            for (auto [pc, count] : s_profile->leaves()) hot[symbols.find(pc)].emplace_back(pc, count);

            std::unordered_set<int> done;
            std::vector<int> calls;
            std::size_t bytes = 0;
            auto write = [&](int id) {
                if (!symbols.inMainModule(id) || !done.insert(id).second) return;
                auto const& f = symbols.function(id);
                if (bytes + (f.end - f.begin) > kMaxCode) return;
                bytes += f.end - f.begin;
                auto begin = f.begin;
                out += dump.describe(id, calls);
                if (auto it = hot.find(id); it != hot.end()) {
                    std::ranges::sort(it->second);
                    out += "hot";
                    for (auto [pc, count] : it->second) fmt::format_to(std::back_inserter(out), " {:x}:{}", pc - begin, count);
                    out += '\n';
                }
            };
            out += "\n[code]\n";
            for (auto r : s_profile->byTotal()) {
                if (s_profile->percent(r.count) < kMinCodePercent) break;
                write(r.function);
            }
            out += "\n[called]\n";
            auto direct = std::move(calls);
            calls = {};
            for (int id : direct) write(id);

            out += "\n[tables]\n";
            for (auto name : {
                "_ZTV10GameObject", "_ZTV18EnhancedGameObject", "_ZTV16EffectGameObject", "_ZTV9PlayLayer",
                "_ZTV12PlayerObject", "_ZTV15GJEffectManager", "_ZTV11CCMoveCNode", "_ZTVN7cocos2d8CCSpriteE",
                "_ZTVN7cocos2d17CCSpriteBatchNodeE",
            }) {
                out += dump.vtable(name);
            }
        }

        std::string build() {
            std::string out = "Render Optimizer CPU report 1\n";
            fmt::format_to(
                std::back_inserter(out), "mod {} | geode {} | gd {} | {}\n", Mod::get()->getVersion().toVString(),
                Loader::get()->getVersion().toVString(), Loader::get()->getGameVersion(), GEODE_PLATFORM_NAME
            );
            writeDevice(out);
            writeLevel(out);
            fmt::format_to(
                std::back_inserter(out), "samples {} | dropped {} | particles {}%\noptimizations {}\nmods:", s_profile->samples(),
                sampler().dropped(), quality::particles(), opt::toJson().dump(matjson::NO_INDENTATION)
            );
            for (auto mod : Loader::get()->getAllMods()) {
                if (mod->isLoaded()) out += fmt::format(" {} {}", mod->getID(), mod->getVersion().toVString());
            }
            out += '\n';
            fmt::format_to(
                std::back_inserter(out), "\n[hooks]\n{:6.2f}% all\n", s_profile->percent(s_profile->hookSamples())
            );
            for (auto const& h : s_profile->byHook()) {
                fmt::format_to(std::back_inserter(out), "{:6.2f}% {}\n", s_profile->percent(h.count), h.name);
            }
            writeRows(out, "self", s_profile->bySelf());
            writeRows(out, "total", s_profile->byTotal());
            out += "\n[tree: total self]\n" + s_profile->tree(0.1);
            writeCode(out);
            out += "\n[end]\n";
            return out;
        }

        // 파일 앱과 채팅 앱에서 바로 고를 수 있는 다운로드 폴더에 저장한다. 안 되면 모드 저장 폴더에 둔다.
        std::string write(std::string const& text) {
            std::string const folder = "/storage/emulated/0/Download/";
            for (auto name : { "render-optimizer-report.txt", "render-optimizer-report-2.txt" }) { // 게임을 다시 깔면 옛 파일은 못 고친다
                if (file::writeString(folder + name, text)) return std::string("Download/") + name;
            }
            auto path = Mod::get()->getSaveDir() / "render-optimizer-report.txt";
            return file::writeString(path, text) ? path.string() : "";
        }
    }

    void setActive(bool on) {
        s_active = on;
        if (on) {
            s_profile.emplace(geode::base::get());
            clear();
        }
        else {
            sampler().setRecording(false);
            sampler().stop();
        }
    }

    void onLevelLoaded() {
        if (s_active) clear(); // 레벨을 읽는 동안의 기록은 버린다
    }

    void onFrame(double frameMs, double workMs) {
        if (!s_active) return;
        auto pl = PlayLayer::get();
        bool playing = pl && !pl->m_isPaused;
        bool running = sampler().start(); // 게임으로 돌아올 때 GL 스레드가 바뀔 수 있다
        sampler().setRecording(playing && running);
        if (!playing) return;

        auto& t = s_totals;
        ++t.frames;
        t.frameMs += frameMs;
        t.workMs += workMs;
        ++t.histogram[std::min(static_cast<std::size_t>(std::max(workMs, 0.0) / 10), t.histogram.size() - 1)];
        double now = pl->m_gameState.m_levelTime;
        if (now > s_lastLevelTime && now < s_lastLevelTime + 1) t.levelSeconds += now - s_lastLevelTime;
        s_lastLevelTime = now;
        for (std::size_t i = 0; i < std::size(kCounters); ++i) t.counters[i] += pl->*kCounters[i].field;
        if (auto effects = pl->m_effectManager) {
            t.moveActions += static_cast<double>(effects->m_moveActionVector.size());
            t.rotateActions += static_cast<double>(effects->m_rotationActionVector.size());
            t.transformActions += static_cast<double>(effects->m_transformActionVector.size());
            t.followActions += static_cast<double>(effects->m_followActionVector.size() + effects->m_followPlayerActionVector.size());
            t.pulses += static_cast<double>(effects->m_pulseEffectVector.size());
        }
    }

    std::string summary() {
        if (!s_active) return "";
        collect();
        if (!sampler().running()) return "cpu sampling does not work on this phone\n";
        std::string out;
        auto put = std::back_inserter(out);
        int core = sched_getcpu();
        fmt::format_to(
            put, "core {} at {:.2f} of {:.2f} GHz\n", core,
            static_cast<double>(android::coreNumber(core, "cpufreq/scaling_cur_freq")) / 1e6,
            static_cast<double>(android::coreNumber(core, "cpufreq/cpuinfo_max_freq")) / 1e6
        );
        if (s_profile->samples() < 100) return out + "play a level to see where the time goes\n";
        fmt::format_to(put, "time per function, {} samples\nwith the functions it calls:\n", s_profile->samples());
        int lines = 0;
        for (auto r : s_profile->byTotal()) {
            auto percent = s_profile->percent(r.count);
            if (percent > 95 || !s_profile->symbols().inMainModule(r.function)) continue; // 모든 것을 감싸는 함수는 뺀다
            fmt::format_to(put, "{:3.0f}% {}\n", percent, s_profile->symbols().name(r.function));
            if (++lines == 10) break;
        }
        out += "by itself:\n";
        lines = 0;
        for (auto r : s_profile->bySelf()) {
            fmt::format_to(put, "{:3.0f}% {}\n", s_profile->percent(r.count), s_profile->symbols().name(r.function));
            if (++lines == 8) break;
        }
        if (s_profile->hookSamples()) {
            fmt::format_to(put, "changes made by mods: {:.0f}%\n", s_profile->percent(s_profile->hookSamples()));
            lines = 0;
            for (auto const& h : s_profile->byHook()) {
                if (s_profile->percent(h.count) < 0.5 || ++lines > 4) break;
                fmt::format_to(put, "{:3.0f}% {}\n", s_profile->percent(h.count), h.name);
            }
        }
        return out;
    }

    void saveReport() {
        if (!s_active) return;
        collect();
        if (s_profile->samples() < s_savedSamples + kMinSamples) return;
        s_savedSamples = s_profile->samples();
        auto where = write(build());
        if (where.empty()) {
            log::error("Could not save the CPU report");
            return Notification::create("CPU report could not be saved", NotificationIcon::Error)->show();
        }
        log::info("CPU report saved to {}", where);
        Notification::create("CPU report saved: " + where, NotificationIcon::Success, 3)->show();
    }
}

#endif
