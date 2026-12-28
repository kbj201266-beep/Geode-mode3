#include "Session.hpp"

#include <Geode/loader/GameEvent.hpp>
#include <Geode/loader/SettingV3.hpp>

using namespace geode::prelude;

$on_game(Loaded) {
    gro::Session::get().onGameLoaded();

#ifdef GEODE_IS_WINDOWS
    listenForKeybindSettingPresses("benchmark-key", [](Keybind const&, bool down, bool repeat, double) {
        if (down && !repeat) gro::Session::get().toggleBenchmark();
    });
    listenForKeybindSettingPresses("overlay-key", [](Keybind const&, bool down, bool repeat, double) {
        if (down && !repeat) gro::Session::get().toggleOverlay();
    });
#endif
}
