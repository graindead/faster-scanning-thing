// The mouse in the game's other menus: pointing at a row highlights it, clicking does what green does,
// right-clicking what red does (settings have more: fst_dropdown.h), and the wheel moves through the menu
// or scrolls it. Experimental, so it's off unless FST.ini has menu_mouse=1 under [options].
// The server browser has its own code (fst_serverlist.h).
//
// Every menu is a BaseMenu, and BaseMenu.Update is where the game hands a menu its button presses. The
// game stops calling it for a menu that something else is open over, so a menu that gets here is one
// the frets work in too. FST only moves the highlight and calls the menu's own button functions.
#pragma once

static constexpr uintptr_t RVA_BaseMenuGreen = 0xa2c70, RVA_BaseMenuGreenUp = 0x17d60; // green in a menu that does nothing with it
static constexpr uintptr_t RVA_MenuShowScroll = 0xa20a0;         // void (BaseMenu*, MI*): moves the scroll view to kMenuWindow
static constexpr uintptr_t RVA_PlayerJoined = 0x186460;          // bool (player*, MI*)
static constexpr uintptr_t RVA_ColorEditorOpen = 0x72a80, RVA_SongPathsOpen = 0x21eb90, RVA_ContentPathsOpen = 0x13c440; // bool (MI*)
static constexpr uintptr_t RVA_MouseHeld = 0x28dbdc0;            // bool (int button, MI*)
static constexpr uintptr_t RVA_GetRect = 0x289ac30;              // void (RectTransform*, Rect* out, MI*)
static constexpr uintptr_t RVA_TransformPoint = 0x28a1150;       // void (Transform*, Vector3* point, Vector3* out, MI*)
static constexpr uintptr_t RVA_WorldToScreen = 0x28727d0;        // Vector3* (Vector3* out, Camera*, Vector3*, MI*)
static constexpr uintptr_t RVA_ComponentTransform = 0x288fb10;   // Transform (Component*, MI*)

static constexpr size_t kSlotPaint = 4, kSlotRedraw = 7, kSlotDown = 29, kSlotGreenHeld = 31, kSlotUp = 32, kSlotRed = 35,
                        kSlotGreenUp = 25;  // green let go: what chooses in the song list, the section list and profiles
static constexpr size_t kMenuPlayer = 0x20, kMenuRowsShown = 0x48, kMenuTexts = 0x88, kMenuBackgrounds = 0x90, kMenuProfile = 0x9c,
                        kMenuWindow = 0xe4, kMenuScrollRect = 0xf0, kMenuPressedBy = 0xf8, kMenuOpenSetting = 0x30, kMenuStrings = 0x58,
                        kMenuHoldTime = 0xd8;  // seconds
static constexpr size_t kSetMenu = 0x128, kSetStepper = 0x130, kSetSliders = 0x160;     // BaseSettingMenu
static constexpr size_t kStepValue = 0x10, kStepMin = 0x14, kStepMax = 0x18;
static constexpr size_t kGvPlayers = 0x38, kGvOnlyPlayer = 0x40;
static constexpr size_t kPlayerBusy = 0x2c;
static constexpr uintptr_t RVA_ScreenHeight = 0x2888f00;        // int Screen.height (MI*)
static constexpr uintptr_t RVA_FrameCount = 0x289f1c0;           // int Time.frameCount (MI*)
static constexpr int kSettingsInView = 7, kFramesAway = 5;

static bool mouse_down(int button) { return ((bool (*)(int, void*))(g_base + RVA_MousePressed))(button, nullptr); }
static bool mouse_held(int button) { return ((bool (*)(int, void*))(g_base + RVA_MouseHeld))(button, nullptr); }

enum class MenuKind { None, Plain, Profile, Songs, Setting, Settings, PlayerBox, Practice };

static MenuKind menu_kind(Il2CppObject* menu) {
    static std::unordered_map<void*, MenuKind> known;
    auto it = known.find(menu->klass);
    if (it != known.end()) return it->second;
    MenuKind kind = (menu_slot(menu, kSlotGreen) == (void*)(g_base + RVA_BaseMenuGreen) &&
                     menu_slot(menu, kSlotGreenUp) == (void*)(g_base + RVA_BaseMenuGreenUp)) || is_server_list(menu) ? MenuKind::None : MenuKind::Plain;
    std::string_view name = il2cpp.class_get_name(menu->klass);
    if (name == "SongSelect") kind = MenuKind::Songs;
    else if (name == "PlayerProfileMenu") kind = MenuKind::Profile;
    else if (name == "SettingsMenu") kind = MenuKind::Settings;
    else if (name == "PlayerSelectionMenu") kind = MenuKind::PlayerBox;
    else if (name == "PracticeSectionMenu") kind = MenuKind::Practice;
    else for (void* c = menu->klass; c; c = at<void*>(c, kClassParent))
        if (!strcmp(il2cpp.class_get_name(c), "BaseSettingMenu")) kind = MenuKind::Setting;
    return known[menu->klass] = kind;
}

static int array_size(void* a) { return a ? at<int32_t>(a, 0x18) : 0; }
static Il2CppObject* array_item(void* a, int i) { return i >= 0 && i < array_size(a) ? at<Il2CppObject*>(a, 0x20 + 8 * (size_t)i) : nullptr; }
static Il2CppObject* transform_of(Il2CppObject* component) { return ((ObjFn)(g_base + RVA_ComponentTransform))(component, nullptr); }

static Il2CppObject* camera_of(Il2CppObject* graphic) {
    Il2CppObject* canvas = ((ObjFn)(g_base + RVA_GraphicGetCanvas))(graphic, nullptr);
    if (!unity_alive(canvas) || ((int (*)(Il2CppObject*, void*))(g_base + RVA_CanvasGetRenderMode))(canvas, nullptr) == 0) return nullptr;
    return ((ObjFn)(g_base + RVA_CanvasGetCamera))(canvas, nullptr);
}

// The bars behind the rows, where a menu has them.
static void* menu_bars(Il2CppObject* menu, MenuKind kind) { return at<void*>(menu, kind == MenuKind::Songs ? 0x180 : kMenuBackgrounds); }

// What a menu shows its rows with.
static void* menu_texts(Il2CppObject* menu, MenuKind kind) {
    if (kind == MenuKind::PlayerBox) return at<void*>(menu, 0x180 + 8 * (size_t)std::clamp(at<int32_t>(menu, 0x120), 0, 3));  // one list per page
    if (kind == MenuKind::Practice) return at<void*>(menu, 0x140);
    return at<void*>(menu, kMenuTexts);
}

static int menu_row_count(Il2CppObject* menu, MenuKind kind) {
    // A page of settings that hasn't been opened yet is on screen beside the categories, but not counted yet
    int used = kind == MenuKind::Setting ? array_size(at<void*>(menu, kMenuStrings)) : at<int32_t>(menu, kMenuRowsShown);
    return std::min(array_size(menu_texts(menu, kind)), used);
}

// The row under a point on the screen, or -1. A setting's heading has no background and can't be chosen.
static int menu_row_at(Il2CppObject* menu, MenuKind kind, Vec2 point) {
    void *texts = menu_texts(menu, kind), *backs = menu_bars(menu, kind);
    Il2CppObject* camera = nullptr;
    bool haveCamera = false;
    for (int i = 0, n = menu_row_count(menu, kind); i < n; i++) {
        Il2CppObject *text = array_item(texts, i), *back = array_item(backs, i);
        if (kind == MenuKind::Setting && !unity_alive(back)) continue;
        for (Il2CppObject* part : {back, text}) {
            if (!unity_alive(part) || !on_screen(part)) continue;
            if (!haveCamera) {
                Il2CppObject* graphic = kind == MenuKind::Practice && part == text ? nullptr : part;
                if (!graphic) graphic = at<Il2CppObject*>(menu, 0x138);  // the "paused" text, on the same canvas
                if (!unity_alive(graphic)) return -1;
                camera = camera_of(graphic);
                haveCamera = true;
                Il2CppObject* view = at<Il2CppObject*>(menu, kMenuScrollRect);
                if (unity_alive(view) && !rect_contains(transform_of(view), point, camera)) return -1;  // scrolled out of sight
            }
            if (rect_contains(transform_of(part), point, camera)) return i;
        }
    }
    return -1;
}

// Who a click counts for: the player the menu belongs to, or the first one who could press green in it.
static Il2CppObject* clicking_player(Il2CppObject* menu) {
    auto can = [&](Il2CppObject* p) {
        if (!p || !((bool (*)(Il2CppObject*, void*))(g_base + RVA_PlayerJoined))(p, nullptr)) return false;
        if (at<uint8_t>(p, kPlayerBusy) && !at<uint8_t>(menu, kMenuProfile)) return false;
        void* profile = at<void*>(p, kPlayerProfile);
        return !profile || !at<uint8_t>(profile, kProfileIsRemote);
    };
    void* cls = *(void**)(g_base + RVA_GlobalVariablesTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    void* gv = statics ? at<void*>(statics, 0x8) : nullptr;
    if (!gv) return nullptr;
    Il2CppObject* owner = at<Il2CppObject*>(menu, kMenuPlayer);
    if (!owner) owner = at<Il2CppObject*>(gv, kGvOnlyPlayer);
    if (owner) return can(owner) ? owner : nullptr;
    void* players = at<void*>(gv, kGvPlayers);
    for (int i = 0; i < array_size(players); i++)
        if (can(array_item(players, i))) return array_item(players, i);
    return nullptr;
}

// A window of the game that takes the buttons away from every menu.
static bool editor_open() {
    for (uintptr_t rva : {RVA_ColorEditorOpen, RVA_SongPathsOpen, RVA_ContentPathsOpen})
        if (((bool (*)(void*))(g_base + rva))(nullptr)) return true;
    return false;
}

// As the game does it: the menu knows who pressed only while the button's function runs.
static void press(Il2CppObject* menu, Il2CppObject* player, size_t slot) {
    void** by = (void**)((uint8_t*)menu + kMenuPressedBy);
    p_wbarrier(menu, by, player);
    call_slot(menu, slot);
    *by = nullptr;
}

// Green pressed and let go again
static void press_green(Il2CppObject* menu, Il2CppObject* player) {
    press(menu, player, kSlotGreen);
    if (on_screen(menu) && !at<uint8_t>(menu, kMenuNoControls)) press(menu, player, kSlotGreenUp);
}

static void choose_row(Il2CppObject* menu, int row) {
    if (at<int32_t>(menu, kMenuRow) == row) return;
    put<int32_t>(menu, kMenuRow, row);
    call_slot(menu, kSlotRedraw);
}

// Where a slider's left and right ends are on the screen, halfway up it.
static void slider_ends(Il2CppObject* slider, Il2CppObject* camera, Vec2 (&end)[2]) {
    Il2CppObject* t = transform_of(slider);
    struct { float x, y, w, h; } r{};
    ((void (*)(Il2CppObject*, void*, void*))(g_base + RVA_GetRect))(t, &r, nullptr);
    for (int i = 0; i < 2; i++) {
        Vec3 local{r.x + r.w * (float)i, r.y + r.h / 2, 0}, world{}, screen{};
        ((void (*)(Il2CppObject*, Vec3*, Vec3*, void*))(g_base + RVA_TransformPoint))(t, &local, &world, nullptr);
        if (camera) ((Vec3* (*)(Vec3*, Il2CppObject*, Vec3*, void*))(g_base + RVA_WorldToScreen))(&screen, camera, &world, nullptr);
        else screen = world;
        end[i] = {screen.x, screen.y};
    }
}

// How far along a slider a point is, 0 to 1.
static float along_slider(Il2CppObject* slider, Il2CppObject* camera, float x) {
    Vec2 end[2];
    slider_ends(slider, camera, end);
    return end[1].x > end[0].x ? std::clamp((x - end[0].x) / (end[1].x - end[0].x), 0.0f, 1.0f) : 0;
}

#include "fst_dropdown.h"

// Steps the open setting towards a value with the game's own up and down, so limits and side effects stay its own.
static void step_setting_to(Il2CppObject* menu, float part) {
    void* s = at<void*>(menu, kSetStepper);
    if (!s) return;
    const int lo = at<int32_t>(s, kStepMin), hi = at<int32_t>(s, kStepMax);
    const int want = lo + (int)std::lround(part * (float)(hi - lo));
    bool swapped = false;  // whether "up" lowers this one
    for (int i = 0; i < 400; i++) {
        const int was = at<int32_t>(s, kStepValue);
        if (was == want) return;
        call_slot(menu, (was < want) != swapped ? kSlotUp : kSlotDown);
        if (at<void*>(menu, kSetStepper) != s) return;
        const int is = at<int32_t>(s, kStepValue);
        if (is != was && std::abs(is - want) > std::abs(was - want)) {
            if (i) return;
            swapped = true;
        } else if (is == was || (is < want) != (was < want)) return;  // at its limit, or stepped past it
    }
}

// The slider of the highlighted setting, and the mouse on it.
static Il2CppObject* open_slider(Il2CppObject* menu) { return control_on_row(menu, kSetSliders, at<int32_t>(menu, kMenuRow)); }
static Il2CppObject* row_camera(Il2CppObject* menu) { return camera_of(array_item(at<void*>(menu, kMenuBackgrounds), at<int32_t>(menu, kMenuRow))); }

// Only side to side: the click is known to be on the row, and the slider itself is thin.
static bool on_slider(Il2CppObject* menu, Vec2 point) {
    Il2CppObject* slider = open_slider(menu);
    if (!slider) return false;
    Vec2 end[2];
    slider_ends(slider, row_camera(menu), end);
    const float spare = (end[1].x - end[0].x) * 0.05f;  // the handle sticks out at the ends
    return point.x >= end[0].x - spare && point.x <= end[1].x + spare;
}

static void slide_to(Il2CppObject* menu, Vec2 point) {
    if (Il2CppObject* slider = open_slider(menu)) step_setting_to(menu, along_slider(slider, row_camera(menu), point.x));
}

// Clicking a player's bar at the bottom opens their profile, as Start does, under the same conditions as
// the game's (PlayerProfileMenu.Update). Only a player whose controller has joined has one to open.
static constexpr uintptr_t RVA_ProfileOpen = 0x1a7b10, RVA_MapperOpen = 0x27b360;  // void / bool (this, MI*)
static constexpr size_t kPpMapper = 0x130, kPpBackground = 0x198, kPpOpening = 0x240, kPpBlocked = 0x25a, kPlayerWaiting = 0x2d, kPlayerRewired = 0x18;

static void click_profile(Il2CppObject* menu, Il2CppObject* owner, Vec2 point) {
    Il2CppObject *bar = at<Il2CppObject*>(menu, kPpBackground), *mapper = at<Il2CppObject*>(menu, kPpMapper);
    if (!owner || !at<void*>(owner, kPlayerRewired) || !at<void*>(owner, kPlayerProfile) || at<uint8_t>(menu, kPpBlocked) ||
        (at<uint8_t>(owner, kPlayerWaiting) && !at<uint8_t>(menu, kPpOpening))) return;
    if (unity_alive(mapper) && ((bool (*)(Il2CppObject*, void*))(g_base + RVA_MapperOpen))(mapper, nullptr)) return;
    if (!unity_alive(bar) || !on_screen(bar) || !rect_contains(transform_of(bar), point, camera_of(bar))) return;
    logf("menu mouse: profile %d opened", at<int32_t>(menu, 0x128) + 1);
    ((MenuUpdateFn)(g_base + RVA_ProfileOpen))(menu, nullptr);
}

struct MenuSeen {
    void* klass = nullptr;  // the menu's: another menu can be made where an old one was
    int last = 0; ULONGLONG opened = 0; Vec2 point{}; float notches = 0; bool dragging = false;
    bool dim = false; size_t hiddenBar = 0;  // the field of the bar that's off
    int dimRow = 0, dimFirst = 0;
    Vec2 fretPoint{-1000, -1000};  // the mouse when the frets brought the highlight back
    int hover = -1, hoverRow = 0, hoverFirst = 0;           // the song list: the row under the mouse, and what was chosen then
    int pressed = -1; ULONGLONG pressedAt = 0; bool opens = false;  // a click on a song that hasn't been let go
    int barLit = -1, barPressed = -1; Vec3 barSize{};       // the buttons over the song list: fst_songbar.h
};
static std::unordered_map<Il2CppObject*, MenuSeen> g_menus;

// ---- no highlight while the mouse is off the rows (the server list has its own: see dim_list)
// The menu keeps its highlighted row; it's only painted as the others are. Not in the song list, where the
// chosen song gets it back, nor the settings' categories, where it says which page is open.
struct Paint { float r, g, b, a; };
static constexpr size_t kMenuUnlitText = 0xa0, kMenuUnlitBack = 0xb0, kMenuBar = 0xc0;  // a lit row has the two the other way round
static constexpr size_t kPrLitText = 0x16c, kPrText = 0x17c, kScrollingText = 0x30; // PracticeSectionMenu, and the text in its ScrollingText
static constexpr size_t kSlotGetPaint = 22, kSlotSetPaint = 23;                         // of a Graphic

// The white bar behind the highlighted row, where a menu has one. The player's box has one per page.
static size_t bar_field(Il2CppObject* menu, MenuKind kind) {
    return kind == MenuKind::PlayerBox ? 0x1f8 + 8 * (size_t)std::clamp(at<int32_t>(menu, 0x120), 0, 3) : kMenuBar;
}

static Paint paint_of(Il2CppObject* graphic) {
    Paint p{};
    ((void (*)(Paint*, Il2CppObject*, void*))menu_slot(graphic, kSlotGetPaint))(&p, graphic, at<void*>(graphic->klass, kVtable + 16 * kSlotGetPaint + 8));
    return p;
}

static void set_paint(Il2CppObject* graphic, Paint to) {
    ((void (*)(Il2CppObject*, Paint*, void*))menu_slot(graphic, kSlotSetPaint))(graphic, &to, at<void*>(graphic->klass, kVtable + 16 * kSlotSetPaint + 8));
}

// From one colour to another, if it has the first; how see-through it is can stay its own.
static bool repaint(Il2CppObject* graphic, const Paint& from, Paint to, bool keepAlpha) {
    if (!unity_alive(graphic)) return false;
    const Paint is = paint_of(graphic);
    if (std::fabs(is.r - from.r) + std::fabs(is.g - from.g) + std::fabs(is.b - from.b) > 0.01f) return false;
    if (keepAlpha) to.a = is.a;
    set_paint(graphic, to);
    return true;
}

// Every frame, after whatever the game drew in it.
static void paint_dim(Il2CppObject* menu, MenuKind kind, MenuSeen& seen) {
    const int row = at<int32_t>(menu, kMenuRow);
    const Paint unlitText = at<Paint>(menu, kMenuUnlitText), unlitBack = at<Paint>(menu, kMenuUnlitBack);
    Il2CppObject* text = array_item(menu_texts(menu, kind), row);
    const bool wasLit = repaint(array_item(menu_bars(menu, kind), row), unlitText, unlitBack, false);
    if (kind != MenuKind::Practice) repaint(text, unlitBack, unlitText, true);
    else if (wasLit && unity_alive(text)) repaint(at<Il2CppObject*>(text, kScrollingText), at<Paint>(menu, kPrLitText), at<Paint>(menu, kPrText), true);
    const size_t field = bar_field(menu, kind);
    Il2CppObject* bar = at<Il2CppObject*>(menu, field);
    if (unity_alive(bar) && on_screen(bar)) {
        game_SetActive(game_GetGameObject(bar, nullptr), false, nullptr);
        seen.hiddenBar = field;
    }
}

static void light_menu(Il2CppObject* menu, MenuSeen& seen) {
    if (!seen.dim) return;
    seen.dim = false;
    Il2CppObject* bar = seen.hiddenBar ? at<Il2CppObject*>(menu, seen.hiddenBar) : nullptr;
    if (unity_alive(bar)) game_SetActive(game_GetGameObject(bar, nullptr), true, nullptr);
    seen.hiddenBar = 0;
    call_slot(menu, kSlotDraw);
}

// ---- the song list: only the highlight follows the mouse. The song chosen with a click or the frets stays
// chosen, so its preview plays on. The game's own painting does it, told of another row for that long.
static constexpr uintptr_t RVA_SongRow = 0x224b90, RVA_SongRowCount = 0x229810;  // object* (int, MI*) / int (MI*): songs and headings
static constexpr size_t kSongArtists = 0x230, kSongCanPlay = 0x71;

// That painting darkens the text of the song it lights, but only drawing the whole list puts it back.
static void unlight_song(Il2CppObject* menu, int row) {
    const int index = at<int32_t>(menu, kMenuScroll) + row;
    if (row < 0 || index < 0 || index >= ((int (*)(void*))(g_base + RVA_SongRowCount))(nullptr)) return;
    Il2CppObject* entry = ((Il2CppObject* (*)(int, void*))(g_base + RVA_SongRow))(index, nullptr);
    const bool grey = entry && !strcmp(il2cpp.class_get_name(entry->klass), "SongEntry") && !at<uint8_t>(entry, kSongCanPlay);
    const float c = grey ? 0.5f : 1.0f;
    for (size_t texts : {kMenuTexts, kSongArtists})
        if (Il2CppObject* text = array_item(at<void*>(menu, texts), row); unity_alive(text)) set_paint(text, {c, c, c, 1});
}

static void paint_hover(Il2CppObject* menu, int row) {
    const int chosen = at<int32_t>(menu, kMenuRow);
    if (row != chosen) unlight_song(menu, chosen);
    put<int32_t>(menu, kMenuRow, row);
    struct PutBack { Il2CppObject* menu; int row; ~PutBack() { put<int32_t>(menu, kMenuRow, row); } } putBack{menu, chosen};
    call_slot(menu, kSlotPaint);
}

static void end_hover(Il2CppObject* menu, MenuSeen& seen) {
    if (seen.hover < 0) return;
    if (seen.hover != at<int32_t>(menu, kMenuRow)) unlight_song(menu, seen.hover);
    seen.hover = -1;
    call_slot(menu, kSlotPaint);
}

// Between two rows, or on a heading between them: crossing it isn't leaving the list.
static bool between_rows(Il2CppObject* menu, MenuKind kind, Vec2 point) {
    const float height = (float)((int (*)(void*))(g_base + RVA_ScreenHeight))(nullptr);
    auto near_row = [&](float way) {
        for (float part : {0.02f, 0.05f})
            if (menu_row_at(menu, kind, {point.x, point.y + way * part * height}) >= 0) return true;
        return false;
    };
    return near_row(1) && near_row(-1);
}

// Green with nothing highlighted, or another song than the chosen one, brings the highlight back instead of
// choosing a row that isn't marked.
// Some menus choose when green is let go, so that's left out with it.
struct GreenFns { MenuUpdateFn down, up; };
static std::unordered_map<void*, GreenFns> g_greens;  // by class
static Il2CppObject* g_greenTaken;

static void hk_MenuGreen(Il2CppObject* menu, void* mi) {
    g_greenTaken = nullptr;
    auto it = g_menus.find(menu);
    const bool elsewhere = it != g_menus.end() && it->second.klass == menu->klass && it->second.hover >= 0 && it->second.hover != at<int32_t>(menu, kMenuRow);
    if (it == g_menus.end() || it->second.klass != menu->klass || (!it->second.dim && !elsewhere)) return g_greens[menu->klass].down(menu, mi);
    it->second.fretPoint = it->second.point;
    light_menu(menu, it->second);
    end_hover(menu, it->second);
    g_greenTaken = menu;
}

static void hk_MenuGreenUp(Il2CppObject* menu, void* mi) {
    if (g_greenTaken != menu) return g_greens[menu->klass].up(menu, mi);
    g_greenTaken = nullptr;
}

static void take_greens(Il2CppObject* menu) {  // the game calls both through the class's table of functions
    if (g_greens.find(menu->klass) != g_greens.end()) return;
    g_greens[menu->klass] = {(MenuUpdateFn)menu_slot(menu, kSlotGreen), (MenuUpdateFn)menu_slot(menu, kSlotGreenUp)};
    put<void*>(menu->klass, kVtable + 16 * kSlotGreen, (void*)hk_MenuGreen);
    put<void*>(menu->klass, kVtable + 16 * kSlotGreenUp, (void*)hk_MenuGreenUp);
}

static void dim_menu(Il2CppObject* menu, MenuKind kind, MenuSeen& seen) {
    take_greens(menu);
    seen.dim = true;
    seen.dimRow = at<int32_t>(menu, kMenuRow);
    seen.dimFirst = at<int32_t>(menu, kMenuScroll);
    paint_dim(menu, kind, seen);
}

#include "fst_songbar.h"

// A click chooses a song, a click on the chosen one opens it when it's let go, and holding the button does
// what holding green does: a setlist, or a start of the one that's open.
static void songs_mouse(Il2CppObject* menu, Il2CppObject* player, MenuSeen& seen, Vec2 point, bool moved, bool pressed, bool held, int row, ULONGLONG now) {
    if (pressed && row >= 0) {
        end_hover(menu, seen);
        seen.opens = row == at<int32_t>(menu, kMenuRow);
        seen.pressed = row;
        seen.pressedAt = now;
        if (!seen.opens) logf("menu mouse: song row %d chosen", row + 1);
        choose_row(menu, row);
        return;
    }
    if (seen.pressed >= 0) {
        if (row != seen.pressed || row != at<int32_t>(menu, kMenuRow)) seen.pressed = -1;  // moved off it, or the frets moved
        else if (!held) {
            seen.pressed = -1;
            if (!seen.opens) return;
            logf("menu mouse: SongSelect: row %d clicked", row + 1);
            press_green(menu, player);
        } else if (now - seen.pressedAt >= (ULONGLONG)(at<float>(menu, kMenuHoldTime) * 1000)) {
            seen.pressed = -1;
            logf("menu mouse: song row %d held", row + 1);
            press(menu, player, kSlotGreen);
            press(menu, player, kSlotGreenHeld);
        }
        return;
    }
    if (!moved || std::hypot(point.x - seen.fretPoint.x, point.y - seen.fretPoint.y) <= kFretNudge) return;
    seen.fretPoint = {-1000, -1000};
    if (row < 0) {
        if (!between_rows(menu, MenuKind::Songs, point)) end_hover(menu, seen);
        return;
    }
    take_greens(menu);
    if (row != seen.hover) {
        unlight_song(menu, seen.hover);
        paint_hover(menu, row);
    }
    seen.hover = row;
    seen.hoverRow = at<int32_t>(menu, kMenuRow);
    seen.hoverFirst = at<int32_t>(menu, kMenuScroll);
}

// After the game's own update of a menu, on the game's main thread.
static void menu_mouse(Il2CppObject* menu) {
    if (!g_menuMouse) {  // switched off: a menu the mouse had changed goes back to how the game has it
        if (g_list.menu == menu) close_list();
        if (auto it = g_menus.find(menu); it != g_menus.end()) {
            if (it->second.klass != menu->klass) { g_menus.erase(it); return; }
            light_menu(menu, it->second);
            end_hover(menu, it->second);
            if (it->second.barLit >= 0) light_bar(menu, it->second, -1);
            g_menus.erase(it);
        }
        return;
    }
    const MenuKind kind = menu_kind(menu);
    if (kind == MenuKind::None) return;
    static ULONGLONG frontSince;
    static struct { Il2CppObject* menu; int row; ULONGLONG at; } next;  // a setting clicked while the categories had the buttons
    const ULONGLONG now = GetTickCount64();
    // Frames, not time: changing the audio backend holds up the whole game for longer than a menu takes to open
    const int frame = ((int (*)(void*))(g_base + RVA_FrameCount))(nullptr);
    if (g_list.menu == menu) g_list.last = frame;
    else if (g_list.menu && frame - g_list.last > kFramesAway) close_list();  // the menu it belongs to has gone
    if (g_menus.size() > 64)  // the game makes new menus each time it loads them
        for (auto it = g_menus.begin(); it != g_menus.end();) it = frame - it->second.last > kFramesAway ? g_menus.erase(it) : std::next(it);
    MenuSeen& seen = g_menus[menu];
    if (seen.klass != menu->klass) { seen = {}; seen.klass = menu->klass; }
    const bool opened = !seen.opened || frame - seen.last > kFramesAway;
    if (opened) {
        light_menu(menu, seen);
        end_hover(menu, seen);
        if (seen.barLit >= 0) light_bar(menu, seen, -1);
        seen = {};
        seen.klass = menu->klass;
        seen.opened = now;
    }
    seen.last = frame;
    if (seen.dim && (at<int32_t>(menu, kMenuRow) != seen.dimRow || at<int32_t>(menu, kMenuScroll) != seen.dimFirst ||
                     (seen.hiddenBar && seen.hiddenBar != bar_field(menu, kind)) || at<void*>(menu, kMenuOpenSetting))) {
        seen.fretPoint = seen.point;  // the frets did something
        light_menu(menu, seen);
    }
    if (seen.dim) paint_dim(menu, kind, seen);
    if (seen.hover >= 0 && (at<int32_t>(menu, kMenuRow) != seen.hoverRow || at<int32_t>(menu, kMenuScroll) != seen.hoverFirst)) {
        seen.fretPoint = seen.point;
        end_hover(menu, seen);
    }
    if (seen.hover >= 0) paint_hover(menu, seen.hover);  // the game may have drawn the list again
    if (!window_is_ours()) { frontSince = 0; seen.pressed = seen.barPressed = -1; return; }
    if (!frontSince) frontSince = now;
    const ListMouse m = list_mouse();
    const Vec2 point{m.x, m.y};
    const bool moved = !opened && (m.x != seen.point.x || m.y != seen.point.y);
    seen.point = point;
    const bool back = mouse_down(1), held = mouse_held(0);
    if (back && kind == MenuKind::Profile && close_song_popup()) return;
    const int next_row = next.row;
    const bool clickedBefore = next.menu == menu && now - next.at < 500;
    const bool listOpen = g_list.menu == menu;
    // The frets still work: the list closes when they do something
    if (listOpen && (at<int32_t>(menu, kMenuRow) != g_list.row || at<void*>(menu, kMenuOpenSetting) || at<uint8_t>(menu, kMenuNoControls))) { close_list(); return; }
    if (!moved && m.wheel == 0 && !m.pressed && !back && !seen.dragging && seen.pressed < 0 && seen.barPressed < 0 && !clickedBefore && !(listOpen && g_list.dragging)) return;
    if (!on_screen(menu) || screen_is_fading() || editor_open()) { seen.pressed = seen.barPressed = -1; return; }
    // Not the click that opened this menu, or that brought the window to the front
    const bool settled = now - seen.opened >= kListSettleMs && now - frontSince >= kListSettleMs;
    // The profile menus are always there, at the bottom of the screen; only an open one has rows to choose
    if (kind == MenuKind::Profile) {
        Il2CppObject* owner = at<Il2CppObject*>(menu, kMenuPlayer);
        if (!owner || !at<uint8_t>(owner, kPlayerBusy)) {
            if (m.pressed && settled) click_profile(menu, owner, point);
            return;
        }
    }
    if (moved) ((void (*)(bool, void*))(g_base + RVA_SetCursorVisible))(true, nullptr);
    if (at<uint8_t>(menu, kMenuNoControls)) { seen.pressed = seen.barPressed = -1; return; }
    Il2CppObject* player = clicking_player(menu);
    if (!player) { seen.pressed = seen.barPressed = -1; return; }  // nobody could use the frets here either (their profile is open, or nobody has joined)
    const char* name = il2cpp.class_get_name(menu->klass);

    if (listOpen) {
        list_mouse_input(point, moved, m.pressed && settled, held, back, m.wheel, player);
        return;
    }
    // A checkbox flips, a dropdown shows its list, anything else is opened as green does
    auto click_row = [&](int row) {
        if (kind == MenuKind::Setting) {
            choose_row(menu, row);
            if (flip_checkbox(menu, row, player) || open_list(menu, row)) return;
        }
        logf("menu mouse: %s: row %d clicked", name, row + 1);
        press_green(menu, player);
        if (kind == MenuKind::Setting && at<void*>(menu, kMenuOpenSetting) && on_slider(menu, point)) {
            seen.dragging = true;
            slide_to(menu, point);
        }
    };
    if (clickedBefore) {
        next = {};
        if (!at<void*>(menu, kMenuOpenSetting)) click_row(next_row);
        return;
    }

    if (back) {
        if (!settled) return;
        logf("menu mouse: %s: back", name);
        press(menu, player, kSlotRed);
        return;
    }

    bool settingOpen = kind == MenuKind::Setting && at<void*>(menu, kMenuOpenSetting);
    if (seen.dragging && settingOpen) {
        if (moved) slide_to(menu, point);
        if (held) return;
        seen.dragging = false;  // let go: done with it, so the wheel and the next click aren't the slider's
        press_green(menu, player);
        logf("menu mouse: %s: slider let go", name);
        return;
    }
    seen.dragging = false;

    // The wheel changes an open setting only while the mouse is on it; anywhere else it's done with, and the page scrolls
    if (m.wheel != 0 && settingOpen && menu_row_at(menu, kind, point) != at<int32_t>(menu, kMenuRow)) {
        press_green(menu, player);
        settingOpen = at<void*>(menu, kMenuOpenSetting);
    }
    if (m.wheel != 0) {
        seen.notches += m.wheel;
        int steps = (int)seen.notches;
        seen.notches -= (float)steps;
        Il2CppObject* view = at<Il2CppObject*>(menu, kMenuScrollRect);
        if (!settingOpen && unity_alive(view)) {  // all its rows are there already: only the view moves
            int last = std::max(0, array_size(at<void*>(menu, kMenuStrings)) - kSettingsInView);
            put<int32_t>(menu, kMenuWindow, std::clamp(at<int32_t>(menu, kMenuWindow) - steps, 0, last));
            ((MenuUpdateFn)(g_base + RVA_MenuShowScroll))(menu, nullptr);
        } else {
            seen.fretPoint = point;  // the highlight is on what the wheel chooses until the mouse moves on
            seen.pressed = seen.barPressed = -1;
            end_hover(menu, seen);
            for (int i = 0; i < std::min(std::abs(steps), 30); i++) call_slot(menu, steps > 0 ? kSlotUp : kSlotDown);
            return;
        }
    }

    int row = menu_row_at(menu, kind, point);
    if (kind != MenuKind::Songs && kind != MenuKind::Settings && !settingOpen) {
        if (row >= 0) { seen.fretPoint = {-1000, -1000}; light_menu(menu, seen); }
        else if (moved && !seen.dim && std::hypot(point.x - seen.fretPoint.x, point.y - seen.fretPoint.y) > kFretNudge && !between_rows(menu, kind, point)) dim_menu(menu, kind, seen);
    }
    if (kind == MenuKind::Songs) {
        if (!bar_mouse(menu, player, seen, point, m.pressed && settled, held, now)) songs_mouse(menu, player, seen, point, moved, m.pressed && settled, held, row, now);
        return;
    }
    if (row >= 0 && !settingOpen) choose_row(menu, row);
    if (!m.pressed || !settled) return;

    if (kind == MenuKind::Setting && row < 0) {  // a category on the left
        Il2CppObject* categories = at<Il2CppObject*>(menu, kSetMenu);
        int to = unity_alive(categories) ? menu_row_at(categories, menu_kind(categories), point) : -1;
        if (to < 0) return;
        if (settingOpen) press(menu, player, kSlotRed);
        press(menu, player, kSlotRed);
        choose_row(categories, to);
        logf("menu mouse: %s: to category %d", name, to + 1);
        return;
    }
    if (kind == MenuKind::Settings && row < 0) {  // a setting on the right
        for (size_t off = 0x128; off <= 0x140; off += 8) {
            Il2CppObject* panel = at<Il2CppObject*>(menu, off);
            int to = unity_alive(panel) && on_screen(panel) ? menu_row_at(panel, menu_kind(panel), point) : -1;
            if (to < 0) continue;
            press_green(menu, player);
            next = {panel, to, now};
            logf("menu mouse: %s: into its settings, row %d", name, to + 1);
            return;
        }
    }
    if (row < 0) return;

    if (settingOpen) {
        const bool another = row != at<int32_t>(menu, kMenuRow);
        if (!another && on_slider(menu, point)) {
            seen.dragging = true;
            slide_to(menu, point);
            return;
        }
        press_green(menu, player);  // done with the one that's open
        if (!another) return;
        choose_row(menu, row);
    }
    click_row(row);
}
