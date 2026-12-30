// fst_highways.h: part of fst.cpp, split out only to keep files small. It is included by
// fst.cpp at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: the highway layouts for 2 to 4 players (F8).

// ---------------------------------------------------------------- highway layouts
// The game gives each player's camera a full-height column of the screen (1/n wide) and tilts
// it by max(0, min(2(n-2), n-1)) for n players: nothing for 1 or 2, then a jump to 2 for three
// and 3 for four. That raises the camera, stretches the frets and shrinks the HUD.
// With one of FST's layouts on, this PC's player gets exactly the single-player view (a camera
// told there is 1 player, drawing over the whole screen), so it sits in the middle at its normal
// size. The others are told there are 2 players (same angle, frets and HUD as a two-player
// highway) and are drawn smaller in the room left beside it. Only what is drawn changes.
// This is for online play: with several players on this PC (or none, when spectating) there is no
// main highway, so those songs always look as the game draws them.
// F8 during a song switches; FST.ini keeps a choice for each number of players.
static constexpr uintptr_t RVA_PlayerCameraUpdate = 0x29b150;  // void (PlayerCamera*, MI*)
static const uint8_t kPlayerCameraUpdatePrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x50};  // push rbx; sub rsp, 0x50
static constexpr uintptr_t RVA_CameraSetRect = 0x2873180;      // void (Camera*, Rect*, MI*)
static constexpr uintptr_t RVA_CameraGetDepth = 0x2872ab0;     // float (Camera*, MI*)
static constexpr uintptr_t RVA_ScreenGetWidth = 0x2889050;     // int (MI*)
static constexpr uintptr_t RVA_ScreenGetHeight = 0x2888f00;    // int (MI*)
// PlayerCamera fields
static constexpr size_t kPcCountSerialized = 0x20, kPcCountShown = 0x24, kPcCount = 0x28, kPcMoving = 0x34,
                        kPcPlayer = 0x38, kPcCamera = 0x80, kPcShake = 0x88, kPcReleased = 0x9e;
// BasePlayer, GameManager, player and profile fields
static constexpr size_t kBpGameManager = 0x20, kBpPlayer = 0x88, kBpVisualIndex = 0xa0;
static constexpr size_t kGmGlobals = 0x28, kGmPlayers = 0x58, kGmPlayerCount = 0x190;
static constexpr size_t kGvGameMode = 0x50;
static constexpr int32_t kVersus = 2;
static constexpr size_t kPlayerProfile = 0x10, kProfileIsRemote = 0xb1;

template <class T> static void put(void* p, size_t off, T v) { *(T*)((uint8_t*)p + off) = v; }
struct UnityRect { float x, y, w, h; };
using SetRectFn = void (*)(Il2CppObject*, const UnityRect*, void*);
static MenuUpdateFn orig_PlayerCameraUpdate;
static SetRectFn game_CameraSetRect;
static float (*game_CameraGetDepth)(Il2CppObject*, void*);
static void (*unity_CameraSetDepth)(Il2CppObject*, float);  // the engine's own function; the game has no wrapper for it
static GetIntFn game_ScreenWidth, game_ScreenHeight;

// With four highways one side gets two of the others: "pair left" or "pair right".
enum HighwayLayout { kLayoutGame = 0, kLayoutCenterPairLeft, kLayoutCenterPairRight, kLayoutRowPairLeft, kLayoutRowPairRight, kLayoutCount };
static const char* const kLayoutNames[kLayoutCount] = {"default", "full-size center, pair left", "full-size center, pair right",
                                                       "single row, pair left", "single row, pair right"};
static int g_layouts[5];             // the choice for a song with 2, 3 or 4 players
static int g_layout = kLayoutGame;  // the one for the song being played
static bool g_f8Down;

// Where a highway goes: middle (0..1 across), bottom (0..1 of the normal height), size (1 = a two-player highway).
struct Slot { float cx, bottom, size; };
// A highway of size 1 is 0.43 of the screen wide, which leaves 0.285 on each side of yours.
// One other, in a song for two: on the left or the right, the side of the layout's pair.
// Two others: one on each side, the same in every layout.
static const Slot kSlots3[3] = {{0.144f, 0, 0.67f}, {0.856f, 0, 0.67f}, {}};
// Three others: [layout - 1][the other players, in the game's order]
static const Slot kSlots4[kLayoutCount - 1][3] = {
    // the pair is stacked, just far enough apart for the lower one's solo counter (its top is at 0.7
    // of its height); the score box is on the other side (move_score_box)
    {{0.144f, 0, 0.5f}, {0.144f, 0.36f, 0.5f}, {0.856f, 0, 0.5f}},
    {{0.144f, 0, 0.5f}, {0.856f, 0, 0.5f}, {0.856f, 0.36f, 0.5f}},
    // in a row, as big as two fit on one side
    {{0.071f, 0, 0.33f}, {0.214f, 0, 0.33f}, {0.856f, 0, 0.33f}},
    {{0.144f, 0, 0.33f}, {0.786f, 0, 0.33f}, {0.929f, 0, 0.33f}},
};

// In versus every highway has a scoreboard above it (its top is at 0.8 of the highway's height), so
// the upper one of a stacked pair goes higher.
static constexpr float kVersusStackBottom = 0.42f;

// layout2, layout3 and layout4 in FST.ini. Up to v2.3.0 there was one choice for all, "layout",
// which still counts for the sizes without one of their own.
static int read_layouts() {  // one digit for each number of players
    auto choice = [](const wchar_t* key, int none) {
        int v = (int)GetPrivateProfileIntW(L"highways", key, none, g_iniPath);
        return v >= 0 && v < kLayoutCount ? v : none;
    };
    int all = choice(L"layout", kLayoutGame);
    return choice(L"layout2", all) * 100 + choice(L"layout3", all) * 10 + choice(L"layout4", all);
}

static std::atomic<int> g_layoutsRead{-1};  // from a changed FST.ini, for the main thread to take; -1: nothing new

static void set_layouts(int read) {
    g_layouts[2] = read / 100;
    g_layouts[3] = read / 10 % 10;
    g_layouts[4] = read % 10;
}

static std::string layouts_text() {
    std::string s;
    for (int n = 2; n <= 4; n++) s += (n > 2 ? "; " : "") + std::to_string(n) + " players: " + kLayoutNames[g_layouts[n]];
    return s;
}

static bool pair_on_right(int layout) { return layout == kLayoutCenterPairRight || layout == kLayoutRowPairRight; }

// In a song for two only the side matters: F8 goes default, left, right. With two others the layouts are
// all the same, so it only goes between one of them (the one used last) and the default. The choice is
// kept for songs with this many players; when someone leaves, it is still the one the song started with.
static void next_layout(int players, int others) {
    if (players < 2 || players > 4) return;
    static int lastCustom[5] = {kLayoutCenterPairLeft, kLayoutCenterPairLeft, kLayoutCenterPairLeft, kLayoutCenterPairLeft, kLayoutCenterPairLeft};
    int &now = g_layouts[players], &last = lastCustom[players];
    if (now != kLayoutGame) last = now;
    if (players == 2) {
        if (now == kLayoutGame) now = pair_on_right(last) ? last - 1 : last;
        else now = pair_on_right(now) ? kLayoutGame : now + 1;
    } else if (others < 3) now = now == kLayoutGame ? last : kLayoutGame;
    else now = (now + 1) % kLayoutCount;
    g_layout = now;
    const wchar_t key[] = {L'l', L'a', L'y', L'o', L'u', L't', (wchar_t)(L'0' + players), 0};
    const wchar_t value[] = {(wchar_t)(L'0' + now), 0};
    bool saved = WritePrivateProfileStringW(L"highways", key, value, g_iniPath) != 0;
    logf("F8: highway layout for %d players: %s%s", players, kLayoutNames[now], saved ? "" : " (couldn't save it to FST.ini)");
}

static void poll_layout_key(bool usable, int players, int others) {
    bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (down && !g_f8Down && usable && window_is_ours()) next_layout(players, others);
    g_f8Down = down;
}

// Who is in the song. local: the position (visualIndex) of this PC's player, -1 unless there is
// exactly one. When an online player leaves, the game hides their highway and takes them out of
// its player list, but keeps the player count and everyone's position.
struct Seats { int local = -1, others = 0; bool other[4] = {}; };

static Seats find_seats(Il2CppObject* gm) {
    auto* players = at<Il2CppArray*>(gm, kGmPlayers);
    Seats s;
    int locals = 0;
    for (uintptr_t i = 0; players && i < players->max_length; i++) {
        auto* bp = at<Il2CppObject*>(players, kArrayData + i * sizeof(void*));
        if (!unity_alive(bp)) continue;
        Il2CppObject* player = at<Il2CppObject*>(bp, kBpPlayer);
        Il2CppObject* profile = player ? at<Il2CppObject*>(player, kPlayerProfile) : nullptr;
        int pos = at<int32_t>(bp, kBpVisualIndex);
        if (!profile || pos < 0 || pos > 3) continue;
        if (at<uint8_t>(profile, kProfileIsRemote)) s.others += !s.other[pos], s.other[pos] = true;
        else s.local = pos, locals++;
    }
    if (locals != 1) s.local = -1;
    return s;
}

// How much of the screen's width a highway gets. A two-player highway's column is half the screen; at
// the edges, keep its middle where it belongs.
static float slot_width(const Slot& s) { return std::min({0.5f * s.size, 2 * s.cx, 2 * (1 - s.cx)}); }

// slot: null for this PC's player
static void place_highway(Il2CppObject* camera, const Slot* slot) {
    float width = (float)game_ScreenWidth(nullptr), height = (float)game_ScreenHeight(nullptr);
    if (width <= 0 || height <= 0) return;
    float full = width / height / (16.0f / 9.0f);  // the game's own height for every highway
    UnityRect r{0, 0, 1, full};
    if (slot) {
        float w = slot_width(*slot);
        r = {slot->cx - w / 2, slot->bottom * full, w, slot->size * full};
    }
    game_CameraSetRect(camera, &r, nullptr);
}

// With the game's online setting for where your highway goes, a song starts by swapping it with the
// one that's there: the two trade places on the screen and positions, and the game no longer places
// their cameras (kPcReleased). So FST puts those back in their columns when its layout is turned off.
static void place_in_column(Il2CppObject* camera, int pos, int players) {
    float width = (float)game_ScreenWidth(nullptr), height = (float)game_ScreenHeight(nullptr);
    if (width <= 0 || height <= 0) return;
    UnityRect r{(float)pos / players, 0, 1.0f / players, width / height / (16.0f / 9.0f)};
    game_CameraSetRect(camera, &r, nullptr);
}

// Highway cameras draw in order of depth. Yours is raised a little so it draws over the others.
static Il2CppObject* g_raisedCamera;
static float g_raisedFrom;
static constexpr float kRaise = 0.5f;

static void raise_highway(Il2CppObject* camera, bool raise) {
    if (!unity_CameraSetDepth) return;
    float depth = game_CameraGetDepth(camera, nullptr);
    bool raised = camera == g_raisedCamera && depth == g_raisedFrom + kRaise;
    if (raise == raised) return;
    if (raise) g_raisedCamera = camera, g_raisedFrom = depth;
    else g_raisedCamera = nullptr;
    unity_CameraSetDepth(camera, raise ? depth + kRaise : g_raisedFrom);
}

static void (*p_gchandle_free)(uint32_t);

// The score box is in the scene's "HUD" object, which the game puts at the same place on the right
// for 3 and 4 players, and between the highways for 2. FST moves it in three cases:
// - a layout for two players: to where it is for 3 and 4, as your highway is in the middle
// - a stacked pair of highways is on the right, below it: to the left, where there is room
// - the game's own layout: up a little. The combo counter that drops out of the box at 50 notes
//   otherwise covers the solo counter of the highway on the far right.
// It is only ever moved between these places, so a HUD anywhere else stays put.
static constexpr uintptr_t RVA_GameObjectFind = 0x2892190;         // GameObject (string, MI*)
static constexpr uintptr_t RVA_GameObjectGetTransform = 0x2892b20; // Transform (GameObject*, MI*)
static constexpr uintptr_t RVA_GetLocalPosition = 0x28a1490;       // Vector3* (Vector3* result, Transform*, MI*)
static constexpr uintptr_t RVA_SetLocalPosition = 0x28a1ab0;       // void (Transform*, Vector3*, MI*)
static constexpr uintptr_t RVA_HudString = 0x3d08900;              // "HUD"; the game has loaded it by the time a song runs
struct UnityVec3 { float x, y, z; };
struct HudPlace { float x, y; };                                   // 108 pixels per unit at 1080p
static constexpr HudPlace kHudGame{0.9f, 3.0f}, kHudGame2{-6.0f, 2.0f}, kHudLeft{-13.06f, 3.0f}, kHudRaised{0.9f, 3.45f};

// A Unity object FST looks up and keeps between frames. Nothing in the game refers to that
// particular wrapper, so the garbage collector may take it; a weak handle says when it has.
struct KeptObject {
    uint32_t handle = 0;
    Il2CppObject* get() const { return handle ? p_gchandle_get_target(handle) : nullptr; }
    void set(Il2CppObject* o) {
        if (handle && p_gchandle_free) p_gchandle_free(handle);
        handle = o ? p_gchandle_new_weakref(o, false) : 0;
    }
};

static void move_score_box(Il2CppObject* gm, const HudPlace& to) {
    static KeptObject kept;
    static Il2CppObject* hudOf;
    static ULONGLONG nextLook;
    Il2CppObject* hud = kept.get();
    if (hudOf != gm || !unity_alive(hud)) {
        ULONGLONG now = GetTickCount64();
        if (hudOf == gm && now < nextLook) return;  // not there (some modes hide it); looking is slow
        hudOf = gm, nextLook = now + 1000;
        kept.set(nullptr);
        auto name = *(uintptr_t*)(g_base + RVA_HudString);
        if (!name || (name & 1)) return;
        Il2CppObject* go = ((ObjFn)(g_base + RVA_GameObjectFind))((Il2CppObject*)name, nullptr);
        if (!unity_alive(go)) return;
        hud = ((ObjFn)(g_base + RVA_GameObjectGetTransform))(go, nullptr);
        if (!unity_alive(hud)) return;
        kept.set(hud);
    }
    UnityVec3 at;
    ((UnityVec3* (*)(UnityVec3*, Il2CppObject*, void*))(g_base + RVA_GetLocalPosition))(&at, hud, nullptr);
    auto is_at = [&](const HudPlace& p) { return std::abs(at.x - p.x) < 0.001f && std::abs(at.y - p.y) < 0.001f; };
    if (is_at(to) || !(is_at(kHudGame) || is_at(kHudGame2) || is_at(kHudLeft) || is_at(kHudRaised))) return;
    at.x = to.x, at.y = to.y;
    ((void (*)(Il2CppObject*, UnityVec3*, void*))(g_base + RVA_SetLocalPosition))(hud, &at, nullptr);
}

// The solo counter sits above the highway, unless the highway is longer than normal (or the accuracy
// box is up): then the game puts it beside the highway, once, when the song loads (RVA 0x144d70), at
//   x = "Solo Move" x / players * (players > 1 ? 1.9 : 1),  y = "Solo Move" y
// "Solo Move" is an empty object next to it that only marks the place. After that the opening zoom
// still moves the counter along, so its y ends up higher with more players.
// A highway FST draws as if there were fewer players needs the x for that many, or the counter covers
// notes. There is no zoom left to follow then, so the y is just the marker's, as in single player.
// In versus the scoreboard is above the highway, so there it goes beside those highways as well.
// A small highway near the edge of the screen has less room beside it; there the counter goes closer.
static constexpr uintptr_t RVA_GetAnchoredPosition = 0x289a930;  // Vector2 (RectTransform*, MI*)
static constexpr uintptr_t RVA_SetAnchoredPosition = 0x289b080;  // void (RectTransform*, Vector2, MI*)
static constexpr uintptr_t RVA_ComponentGetTransform = 0x288fb10; // Transform (Component*, MI*)
static constexpr uintptr_t RVA_TransformGetParent = 0x28a01f0;   // Transform (Transform*, MI*)
static constexpr uintptr_t RVA_TransformFind = 0x28a00a0;        // Transform (Transform*, string, MI*)
static constexpr size_t kBpSoloCounter = 0x58;
struct alignas(8) UnityVec2 { float x, y; };

static float solo_side(int players) { return (players > 1 ? 1.9f : 1.0f) / players; }

static constexpr float kSoloHalfWidth = 95;  // of 1920 units across the screen, like the x

static void place_solo_counter(Il2CppObject* bp, int pos, int players, int shownAs, bool versus, const Slot* slot) {
    // By position. x: where the game put it; dy: how far FST moved it up or down; set: the x it was
    // left at; room: the most x could be there; shownAs: 0 while it is where the game put it
    static struct { Il2CppObject* counter; float x, dy, set, room; int shownAs; } last[4];
    if (shownAs == players && !slot) shownAs = 0;
    Il2CppObject* counter = at<Il2CppObject*>(bp, kBpSoloCounter);
    if (pos < 0 || pos > 3 || !unity_alive(counter)) return;
    Il2CppObject* rect = ((ObjFn)(g_base + RVA_ComponentGetTransform))(counter, nullptr);
    if (!unity_alive(rect)) return;
    auto position = (UnityVec2 (*)(Il2CppObject*, void*))(g_base + RVA_GetAnchoredPosition);
    UnityVec2 p = position(rect, nullptr);
    auto& l = last[pos];
    if (l.counter != counter || p.x != l.set) l = {counter, p.x, 0, p.x, 0, 0};  // new, or the game placed it again
    float room = slot ? slot_width(*slot) / 2 * 1920 / slot->size - kSoloHalfWidth : 1920;
    if (l.shownAs == shownAs && l.room == room) return;
    if (l.x == 0 && !versus) return;  // above the highway: right for any number of players
    if (shownAs) {
        static const char16_t name[] = u"Solo Move";
        Il2CppObject* parent = ((ObjFn)(g_base + RVA_TransformGetParent))(rect, nullptr);
        if (!p_string_new_utf16 || !unity_alive(parent)) return;
        auto find = (Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, void*))(g_base + RVA_TransformFind);
        Il2CppObject* marker = find(parent, (Il2CppObject*)p_string_new_utf16(name, (int32_t)(std::size(name) - 1)), nullptr);
        if (!unity_alive(marker)) return;
        UnityVec2 m = position(marker, nullptr);
        if (!l.shownAs) l.dy = m.y - p.y;  // to undo when the game's layout is back
        p = {std::min(m.x * solo_side(shownAs), room), m.y};
    } else {
        p = {l.x, p.y - l.dy};
    }
    ((void (*)(Il2CppObject*, UnityVec2, void*))(g_base + RVA_SetAnchoredPosition))(rect, p, nullptr);
    l.set = position(rect, nullptr).x;
    l.shownAs = shownAs, l.room = room;
}

// The multiplier ring hangs on a strut ("combo_back"), a flat picture always tilted 26.3 degrees:
// right along the highway's edge for one or two players, but with three or four the camera makes the
// edge steeper and the strut pokes into the highway. The game does turn the star power bar, on the
// same edge, so in the game's own layout the strut takes that angle, and a length to match.
static constexpr uintptr_t RVA_GetLocalEulerAngles = 0x28a1320;  // Vector3* (Vector3* result, Transform*, MI*)
static constexpr uintptr_t RVA_SetLocalEulerAngles = 0x28a19b0;  // void (Transform*, Vector3*, MI*)
static constexpr uintptr_t RVA_GetLocalScale = 0x28a15d0;        // Vector3* (Vector3* result, Transform*, MI*)
static constexpr uintptr_t RVA_SetLocalScale = 0x28a1bf0;        // void (Transform*, Vector3*, MI*)
static constexpr size_t kBpComboCounter = 0x38, kBpSpBar = 0x90;
static constexpr float kStrutAngle = 26.3f, kStrutLength3 = 1.33f, kStrutLength4 = 1.5f;

static void turn_ring_strut(Il2CppObject* bp, int pos, int players, bool gameLayout) {
    static struct { Il2CppObject* combo; KeptObject strut; float angle = 0, scaleY = 0; } last[4];  // by position; the game's own angle and scale
    Il2CppObject *combo = at<Il2CppObject*>(bp, kBpComboCounter), *spBar = at<Il2CppObject*>(bp, kBpSpBar);
    if (pos < 0 || pos > 3 || !p_string_new_utf16 || !unity_alive(combo) || !unity_alive(spBar)) return;
    auto get = [](uintptr_t rva, Il2CppObject* t) { UnityVec3 v; ((UnityVec3* (*)(UnityVec3*, Il2CppObject*, void*))(g_base + rva))(&v, t, nullptr); return v; };
    auto set = [](uintptr_t rva, Il2CppObject* t, UnityVec3 v) { ((void (*)(Il2CppObject*, UnityVec3*, void*))(g_base + rva))(t, &v, nullptr); };
    auto transform = (ObjFn)(g_base + RVA_ComponentGetTransform);
    auto& l = last[pos];
    Il2CppObject* strut = l.strut.get();
    if (l.combo != combo || !unity_alive(strut)) {
        static const char16_t path[] = u"streak_meter/combo_back";
        if (l.combo == combo && l.scaleY == 0) return;  // looked already; this instrument has none
        bool same = l.combo == combo;
        l.combo = combo;
        if (!same) l.scaleY = 0;
        auto find = (Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, void*))(g_base + RVA_TransformFind);
        strut = find(transform(combo, nullptr), (Il2CppObject*)p_string_new_utf16(path, (int32_t)(std::size(path) - 1)), nullptr);
        if (!unity_alive(strut)) return;
        l.strut.set(strut);
        if (!same) l.angle = get(RVA_GetLocalEulerAngles, strut).z, l.scaleY = get(RVA_GetLocalScale, strut).y;
    }
    if (std::abs(l.angle - kStrutAngle) > 0.5f) return;  // not the strut FST knows
    float angle = l.angle, scale = l.scaleY;
    if (gameLayout) {
        angle = get(RVA_GetLocalEulerAngles, transform(spBar, nullptr)).z;
        if (angle < 5 || angle > 30) return;
        scale *= players == 3 ? kStrutLength3 : kStrutLength4;
    }
    UnityVec3 a = get(RVA_GetLocalEulerAngles, strut);
    if (std::abs(a.z - angle) > 0.05f) a.z = angle, set(RVA_SetLocalEulerAngles, strut, a);
    UnityVec3 k = get(RVA_GetLocalScale, strut);
    if (std::abs(k.y - scale) > 0.001f) k.y = scale, set(RVA_SetLocalScale, strut, k);
}

// The game shakes a highway's camera on a broken combo and on drum hits, always back to where the
// camera rests. It notes that place when the camera stops moving, but just before the camera's last
// step. FST switches layouts in a single step, so the place noted was the old layout's and the next
// shake pulled the camera back there. Note it again once the camera is where it belongs, and drop a
// shake that is still running towards the old place.
static constexpr uintptr_t RVA_CameraShakeStart = 0x8ae30;  // void (CameraShake*, MI*)
static constexpr size_t kShakeRunning = 0x69, kShakeReturning = 0x6a;

static void note_resting_place(Il2CppObject* playerCamera) {
    Il2CppObject* shake = at<Il2CppObject*>(playerCamera, kPcShake);
    if (!unity_alive(shake)) return;
    put<uint8_t>(shake, kShakeRunning, 0);
    put<uint8_t>(shake, kShakeReturning, 0);
    ((void (*)(Il2CppObject*, void*))(g_base + RVA_CameraShakeStart))(shake, nullptr);
}

static void hk_PlayerCameraUpdate(Il2CppObject* self, void* mi) {
    if (g_layoutsRead.load(std::memory_order_relaxed) >= 0) set_layouts(g_layoutsRead.exchange(-1));
    Il2CppObject* bp = at<Il2CppObject*>(self, kPcPlayer);
    Il2CppObject* gm = unity_alive(bp) ? at<Il2CppObject*>(bp, kBpGameManager) : nullptr;
    if (!unity_alive(gm)) { orig_PlayerCameraUpdate(self, mi); return; }
    int players = at<int32_t>(gm, kGmPlayerCount);
    int pos = at<int32_t>(bp, kBpVisualIndex);
    Il2CppObject* globals = at<Il2CppObject*>(gm, kGmGlobals);
    bool versus = globals && at<int32_t>(globals, kGvGameMode) == kVersus;
    Seats seats;
    if (players >= 2 && players <= 4) {
        seats = find_seats(gm);
        g_layout = g_layouts[players];
    }
    int local = seats.local;
    bool usable = local >= 0 && local < players;
    poll_layout_key(usable, players, seats.others);
    bool ours = usable && g_layout != kLayoutGame && pos >= 0 && pos < players && (pos == local || seats.other[pos]);
    float want = !ours ? (float)players : pos == local ? 1.0f : 2.0f;
    static Il2CppObject* placed[4];  // the cameras FST has placed, by position
    if (players >= 2 && players <= 4 && at<float>(self, kPcCount) != want) {
        // If the song's opening zoom is running, start it from one step out, as the game does
        bool opening = at<uint8_t>(self, kPcMoving) != 0;
        put<float>(self, kPcCountSerialized, want);
        put<float>(self, kPcCount, want);
        put<float>(self, kPcCountShown, opening ? want + 1 : want);
        put<uint8_t>(self, kPcMoving, 1);  // makes the game's Update apply it
    } else if (!ours && pos >= 0 && pos < 4 && placed[pos] == self) {
        put<uint8_t>(self, kPcMoving, 1);  // same count as before, but the game has to place it again
    }
    bool leftLayout = !ours && pos >= 0 && pos < 4 && placed[pos] == self;
    if (pos >= 0 && pos < 4) placed[pos] = ours ? self : nullptr;
    bool moving = at<uint8_t>(self, kPcMoving) != 0;
    orig_PlayerCameraUpdate(self, mi);
    if (moving && !at<uint8_t>(self, kPcMoving) && players >= 2 && players <= 4) note_resting_place(self);
    Il2CppObject* camera = at<Il2CppObject*>(self, kPcCamera);
    if (!unity_alive(camera)) return;
    if (leftLayout && at<uint8_t>(self, kPcReleased) && pos < players) place_in_column(camera, pos, players);
    raise_highway(camera, ours && pos == local);
    // The others fill the layout's places in the game's order, so when someone leaves the rest
    // re-form. A last one stays on the side it was on, unless the song started with two players.
    static bool onRight[4];
    Slot place{};
    bool other = ours && pos != local;
    if (other) {
        int rank = 0;
        for (int i = 0; i < pos; i++) rank += seats.other[i];
        if (players == 2) onRight[pos] = pair_on_right(g_layout);
        place = seats.others == 3 ? kSlots4[g_layout - 1][rank] : kSlots3[seats.others == 2 ? rank : onRight[pos] ? 1 : 0];
        onRight[pos] = place.cx > 0.5f;
        if (versus && place.bottom > 0) place.bottom = kVersusStackBottom;
    }
    if (players >= 2 && players <= 4) place_solo_counter(bp, pos, players, (int)want, versus, other ? &place : nullptr);
    if (players == 3 || players == 4) turn_ring_strut(bp, pos, players, !ours);
    if (players >= 2 && players <= 4 && (pos == local || local < 0)) {
        bool custom = usable && g_layout != kLayoutGame;
        move_score_box(gm, !custom ? players == 2 ? kHudGame2 : kHudRaised : seats.others == 3 && g_layout == kLayoutCenterPairRight ? kHudLeft : kHudGame);
    }
    if (!ours) return;
    static int shownPlayers, shownLocal, shownOthers;
    if (shownPlayers != players || shownLocal != local || shownOthers != seats.others) {
        shownPlayers = players, shownLocal = local, shownOthers = seats.others;
        logf("highway layout: %s, %d highways, yours is number %d%s", kLayoutNames[g_layout], seats.others + 1, local + 1,
             seats.others + 1 < players ? " (someone left)" : "");
    }
    place_highway(camera, pos == local ? nullptr : &place);
}

// The camera code is only hooked while connected to a lobby: the hook goes in on a menu frame once
// online, and comes out on the main menu or song select once offline, so offline songs run the
// game's own code untouched. (Not on the pause menu: a song may still be on screen after a
// disconnect.) Menus and cameras both update on the main thread, so nothing is running this code
// while it changes.
static uint8_t g_cameraPatch[16];
static bool g_cameraReady, g_cameraHooked;

static void highways_follow_lobby(bool online, Il2CppObject* menu) {
    if (!g_cameraReady || online == g_cameraHooked || (!online && !is_scan_menu(menu))) return;
    constexpr size_t len = sizeof kPlayerCameraUpdatePrologue;
    uint8_t* up = (uint8_t*)(g_base + RVA_PlayerCameraUpdate);
    if (memcmp(up, online ? kPlayerCameraUpdatePrologue : g_cameraPatch, len) != 0) {
        g_cameraReady = false;
        logf("highway camera code was changed by something else; highway layouts %s", online ? "off" : "left as they are");
        return;
    }
    write_code(up, online ? g_cameraPatch : kPlayerCameraUpdatePrologue, len);
    g_cameraHooked = online;
    logf(online ? "online: highway layouts on (now: %s)" : "offline: highway layouts off, camera code restored", layouts_text().c_str());
}

static void install_highways(uint8_t*& nearMem) {
    uint8_t* up = (uint8_t*)(g_base + RVA_PlayerCameraUpdate);
    if (memcmp(up, kPlayerCameraUpdatePrologue, sizeof kPlayerCameraUpdatePrologue) != 0) {
        logf("highway camera code is not what FST expects; highway layouts off");
        return;
    }
    game_CameraSetRect = (SetRectFn)(g_base + RVA_CameraSetRect);
    game_ScreenWidth = (GetIntFn)(g_base + RVA_ScreenGetWidth);
    game_ScreenHeight = (GetIntFn)(g_base + RVA_ScreenGetHeight);
    p_gchandle_free = (decltype(p_gchandle_free))GetProcAddress((HMODULE)g_base, "il2cpp_gchandle_free");
    game_CameraGetDepth = (decltype(game_CameraGetDepth))(g_base + RVA_CameraGetDepth);
    auto resolve = (void* (*)(const char*))GetProcAddress((HMODULE)g_base, "il2cpp_resolve_icall");
    unity_CameraSetDepth = resolve ? (decltype(unity_CameraSetDepth))resolve("UnityEngine.Camera::set_depth") : nullptr;
    if (!unity_CameraSetDepth) logf("camera depth function not found; highways may overlap in the game's order");
    set_layouts(read_layouts());
    orig_PlayerCameraUpdate = (MenuUpdateFn)prepare_hook(nearMem, up, sizeof kPlayerCameraUpdatePrologue, (void*)hk_PlayerCameraUpdate, g_cameraPatch);
    g_cameraReady = true;
    logf("highway layouts ready for online songs with 2 to 4 highways (F8; now: %s)", layouts_text().c_str());
}
