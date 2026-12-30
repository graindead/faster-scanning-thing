// The bar of buttons over the song list, by mouse. It's the game's own row of icons and words: clicking an icon
// does what pressing that button does, and holding it what holding it does. The one under the mouse is drawn larger.
#pragma once

static constexpr uintptr_t RVA_ChildCount = 0x28a1210;           // int (Transform*, MI*)
static constexpr uintptr_t RVA_SearchClosing = 0x209900;        // IEnumerator (SongSelectSearch*, MI*): what Escape starts in it
static constexpr size_t kSongSetlist = 0x1d0, kSetlistTips = 0x140, kSongSkipYellow = 0x27a, kSongSearch = 0x1b8, kSongScoring = 0x210;
static constexpr float kBarGrown = 1.15f;

// In the order they're on the bar, after a spacer: an icon and then its words, each. Yellow, blue and orange do
// their job when they're let go; blue has to be pressed first, or the game takes it for the end of a hold.
struct BarButton { const char* name; size_t first, tap, hold; };
static constexpr BarButton kBarButtons[] = {
    {"green", 0, kSlotGreen, kSlotGreenHeld}, {"red", 0, kSlotRed, 39}, {"yellow", 0, 20, 10}, {"blue", 27, 37, 46}, {"orange", 0, 22, 54}, {"options", 0, 36, 0}};
static constexpr int kBarCount = (int)std::size(kBarButtons), kBarRed = 1;  // red works as it's pressed, not when it's let go

static Il2CppObject* child_of(Il2CppObject* t, int i) { return ((Il2CppObject* (*)(Il2CppObject*, int, void*))(g_base + RVA_GetChild))(t, i, nullptr); }

static Il2CppObject* song_tips(Il2CppObject* menu) {
    Il2CppObject* setlist = at<Il2CppObject*>(menu, kSongSetlist);
    Il2CppObject* tips = unity_alive(setlist) ? at<Il2CppObject*>(setlist, kSetlistTips) : nullptr;
    if (!unity_alive(tips) || !on_screen(tips)) return nullptr;
    Il2CppObject* t = transform_of(tips);
    return ((int (*)(Il2CppObject*, void*))(g_base + RVA_ChildCount))(t, nullptr) > 2 * kBarCount ? t : nullptr;
}

static Il2CppObject* bar_icon(Il2CppObject* menu, int button) {
    Il2CppObject* tips = song_tips(menu);
    return tips ? child_of(tips, 1 + 2 * button) : nullptr;
}

static int bar_button_at(Il2CppObject* menu, Vec2 point) {
    Il2CppObject *tips = song_tips(menu), *row = array_item(at<void*>(menu, kMenuTexts), 0);
    if (!tips || !unity_alive(row)) return -1;
    Il2CppObject* camera = camera_of(row);
    for (int b = 0; b < kBarCount; b++)
        if (Il2CppObject* icon = child_of(tips, 1 + 2 * b); on_screen(icon) && rect_contains(icon, point, camera)) return b;
    return -1;
}

static uint32_t g_songList;  // a handle: the song list the mouse was last in, for close_song_popup

static void light_bar(Il2CppObject* menu, MenuSeen& seen, int button) {
    if (seen.barLit == button) return;
    auto set = [](Il2CppObject* icon, Vec3 v) { ((void (*)(Il2CppObject*, Vec3*, void*))(g_base + RVA_SetLocalScale))(icon, &v, nullptr); };
    if (Il2CppObject* icon = seen.barLit >= 0 ? bar_icon(menu, seen.barLit) : nullptr; unity_alive(icon)) set(icon, seen.barSize);
    seen.barLit = -1;
    Il2CppObject* icon = button >= 0 ? bar_icon(menu, button) : nullptr;
    if (!unity_alive(icon)) return;
    ((Vec3* (*)(Vec3*, Il2CppObject*, void*))(g_base + RVA_GetLocalScale))(&seen.barSize, icon, nullptr);  // each has its own
    set(icon, {seen.barSize.x * kBarGrown, seen.barSize.y * kBarGrown, seen.barSize.z});
    seen.barLit = button;
}

static void press_bar(Il2CppObject* menu, Il2CppObject* player, MenuSeen& seen, int button, bool hold) {
    const BarButton& b = kBarButtons[button];
    logf("menu mouse: song bar: %s%s", b.name, hold ? " held" : "");
    light_bar(menu, seen, -1);  // what this opens has the mouse next
    if (button == 0 && !hold) return press_green(menu, player);
    if (button == 0) press(menu, player, kSlotGreen);
    if (b.first) press(menu, player, b.first);
    press(menu, player, hold ? b.hold : b.tap);
    // Held yellow has the game skip the letting go, which doesn't come from a mouse
    if (hold && b.hold == 10) put<uint8_t>(menu, kSongSkipYellow, 0);
}

// True while the mouse is the bar's.
static bool bar_mouse(Il2CppObject* menu, Il2CppObject* player, MenuSeen& seen, Vec2 point, bool pressed, bool held_, ULONGLONG now) {
    if (seen.pressed >= 0) return false;
    if (held(g_songList) != menu) {
        static const auto keep = (decltype(p_gchandle_new))GetProcAddress((HMODULE)g_base, "il2cpp_gchandle_new");
        if (g_songList && p_gchandle_free) p_gchandle_free(g_songList);
        g_songList = keep ? keep(menu, false) : 0;
    }
    const int on = bar_button_at(menu, point);
    light_bar(menu, seen, on);
    if (on < 0) {
        seen.barPressed = -1;
        return false;
    }
    end_hover(menu, seen);
    if (pressed) {
        seen.barPressed = on;
        seen.pressedAt = now;
        if (on == kBarRed) press_bar(menu, player, seen, on, false);
    }
    if (seen.barPressed >= 0) {
        const int button = seen.barPressed;
        const bool hold = held_ && kBarButtons[button].hold && now - seen.pressedAt >= (ULONGLONG)(at<float>(menu, kMenuHoldTime) * 1000);
        if (on != button) seen.barPressed = -1;
        else if (hold || !held_) {
            seen.barPressed = -1;
            if (hold || button != kBarRed) press_bar(menu, player, seen, button, hold);
        }
    }
    return true;
}

// Search and the scoring info aren't menus, so the mouse would open them and have no way out: a right-click
// closes them as red does. The song list isn't updated behind them; the profile menus always are.
static bool close_song_popup() {
    static int last = -1;  // there are four profile menus, and search takes a frame to close
    const int frame = ((int (*)(void*))(g_base + RVA_FrameCount))(nullptr);
    if (frame == last) return true;
    Il2CppObject* songs = held(g_songList);
    if (!songs) return false;
    Il2CppObject *scoring = at<Il2CppObject*>(songs, kSongScoring), *search = at<Il2CppObject*>(songs, kSongSearch);
    if (on_screen(scoring)) game_SetActive(game_GetGameObject(scoring, nullptr), false, nullptr);
    else if (on_screen(search)) game_StartCoroutine(search, ((ObjFn)(g_base + RVA_SearchClosing))(search, nullptr), nullptr);
    else return false;
    last = frame;
    logf("menu mouse: song list: back");
    return true;
}
