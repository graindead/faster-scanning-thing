// The mouse in the online server browser: the wheel scrolls, pointing at a server highlights it and
// clicking it does what pressing green on it does (the game's own function, so password prompts and
// error messages stay the game's). A Refresh button in the heading row does what yellow does, and
// the headings sort by several columns at once (see SortKey). "mouse=0" under [serverlist] in FST.ini turns it off.
//
// The list (ServerListMenu) draws itself from two numbers it shares with every menu: the first server
// shown and the highlighted row. FST changes those within the game's own limits and has the game redraw.
#pragma once

static constexpr uintptr_t RVA_ServerListGreen = 0x305790;      // void (ServerListMenu*, MI*): join the highlighted server
static constexpr uintptr_t RVA_ServerListYellow = 0x306550;     // void (ServerListMenu*, MI*): search again, unless it already is
static constexpr uintptr_t RVA_ServerListDraw = 0x305c40;       // void (ServerListMenu*, MI*)
static constexpr uintptr_t RVA_ServerListUpdate = 0x306b30;
static constexpr uintptr_t RVA_FadeBehaviourTypeInfo = 0x3cf6ba0; // static field 0 = instance
static constexpr uintptr_t RVA_FadeIsRunning = 0x142870;        // bool (FadeBehaviour*, MI*)
static constexpr uintptr_t RVA_GraphicGetCanvas = 0x29474d0;    // Canvas (Graphic*, MI*)
static constexpr uintptr_t RVA_CanvasGetRenderMode = 0x2ab6070; // int (Canvas*, MI*); 0 = straight on the screen
static constexpr uintptr_t RVA_CanvasGetCamera = 0x2ab62d0;     // Camera (Canvas*, MI*)
static constexpr uintptr_t RVA_RectContainsPoint = 0x2ab71a0;   // bool (RectTransform*, Vector2, Camera*, MI*)
static constexpr uintptr_t RVA_MousePosition = 0x28dc060;       // void (Vector3* out, MI*)
static constexpr uintptr_t RVA_MouseWheel = 0x28dc110;          // void (Vector2* out, MI*)
static constexpr uintptr_t RVA_MousePressed = 0x28dbd40;        // bool (int button, MI*): went down this frame
static constexpr uintptr_t RVA_SetCursorVisible = 0x2875af0;    // void (bool, MI*)

// A class's virtual functions: 16 bytes each (code, method info)
static constexpr size_t kVtable = 0x138, kSlotUpdate = 43, kSlotDraw = 40, kSlotGreen = 23, kSlotYellow = 5;
static constexpr size_t kMenuLastFirst = 0x44,
                        kMenuNoControls = 0x9b;
static constexpr size_t kSlFinder = 0x120, kSlSearching = 0x130, kSlRows = 0x140, kSlCount = 0x158, kSlBar = 0x160, kSlNoServerText = 0x188;
static constexpr size_t kFinderServers = 0x28;                  // List of the servers found
static constexpr ULONGLONG kListSettleMs = 300;
static constexpr int kRowsPerNotch = 3;

struct ListMouse { float x, y, wheel; bool pressed; };
struct Vec2 { float x, y; };
struct Vec3 { float x, y, z; };

static void* menu_slot(Il2CppObject* menu, size_t slot) { return at<void*>(menu->klass, kVtable + 16 * slot); }

static void* g_listClass;  // the server list's class, once two of its functions are FST's (see dim_list)

static bool is_server_list(Il2CppObject* menu) {
    return menu->klass == g_listClass || (
           menu_slot(menu, kSlotUpdate) == (void*)(g_base + RVA_ServerListUpdate) &&
           menu_slot(menu, kSlotDraw) == (void*)(g_base + RVA_ServerListDraw) &&
           menu_slot(menu, kSlotGreen) == (void*)(g_base + RVA_ServerListGreen) &&
           menu_slot(menu, kSlotYellow) == (void*)(g_base + RVA_ServerListYellow));
}

static void call_slot(Il2CppObject* menu, size_t slot) {
    ((MenuUpdateFn)menu_slot(menu, slot))(menu, at<void*>(menu->klass, kVtable + 16 * slot + 8));
}

static ListMouse list_mouse() {
    Vec3 pos{}; Vec2 wheel{};
    ((void (*)(Vec3*, void*))(g_base + RVA_MousePosition))(&pos, nullptr);
    ((void (*)(Vec2*, void*))(g_base + RVA_MouseWheel))(&wheel, nullptr);
    return {pos.x, pos.y, wheel.y, ((bool (*)(int, void*))(g_base + RVA_MousePressed))(0, nullptr)};
}

static bool screen_is_fading() {
    void* cls = *(void**)(g_base + RVA_FadeBehaviourTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    Il2CppObject* fade = statics ? at<Il2CppObject*>(statics, 0) : nullptr;
    return unity_alive(fade) && ((BoolGetFn)(g_base + RVA_FadeIsRunning))(fade, nullptr);
}

// The camera the list is drawn with (none if it's drawn straight on the screen).
static Il2CppObject* list_camera(Il2CppObject* menu) {
    Il2CppObject* text = at<Il2CppObject*>(menu, kSlNoServerText);
    Il2CppObject* canvas = unity_alive(text) ? ((ObjFn)(g_base + RVA_GraphicGetCanvas))(text, nullptr) : nullptr;
    if (!unity_alive(canvas) || ((int (*)(Il2CppObject*, void*))(g_base + RVA_CanvasGetRenderMode))(canvas, nullptr) == 0) return nullptr;
    return ((ObjFn)(g_base + RVA_CanvasGetCamera))(canvas, nullptr);
}

static bool rect_contains(Il2CppObject* rect, Vec2 point, Il2CppObject* camera) {
    // The game's check misses points right on the rectangle's diagonal, so a miss is tried again half a pixel over.
    auto in = [&](Vec2 p) { return ((bool (*)(Il2CppObject*, Vec2, Il2CppObject*, void*))(g_base + RVA_RectContainsPoint))(rect, p, camera, nullptr); };
    return in(point) || in({point.x + 0.5f, point.y});
}

// The row of the list under a point on the screen, or -1.
static int row_at(Il2CppObject* menu, int servers, Vec2 point) {
    Il2CppObject* camera = list_camera(menu);
    void* rows = at<void*>(menu, kSlRows);
    int shown = rows ? std::min(at<int32_t>(rows, 0x18), servers - at<int32_t>(menu, kMenuScroll)) : 0;
    for (int i = 0; i < shown; i++) {
        Il2CppObject* row = at<Il2CppObject*>(rows, 0x20 + 8 * i);
        if (!unity_alive(row)) continue;
        if (rect_contains(((ObjFn)(g_base + RVA_GameObjectGetTransform))(row, nullptr), point, camera)) return i;
    }
    return -1;
}

// ---- the Refresh button: a copy of the game's own "Mode" heading, at the left end of the heading row
static constexpr uintptr_t RVA_Instantiate = 0x2896b30;         // Object (Object, Transform parent, bool worldPosition, MI*)
static constexpr uintptr_t RVA_GetChild = 0x28a0140;           // Transform (Transform*, int, MI*)
static constexpr uintptr_t RVA_GetParent = 0x28a01f0;           // Transform (Transform*, MI*)
static constexpr uintptr_t RVA_GetComponentInChildren = 0x288f780; // Component (Component*, Type, bool includeInactive, MI*)
static constexpr uintptr_t RVA_TranslateText = 0x3379f0;        // void (TranslateTextMeshPro*, MI*): shows originalString in the game's language
static constexpr uintptr_t RVA_ClickedEventCtor = 0x1e1bcc0;    // void (ButtonClickedEvent*, MI*)
static constexpr uintptr_t RVA_PreferredWidth = 0x282a2b0;      // float (TMP_Text*, MI*)
static constexpr uintptr_t RVA_SetAnchorMin = 0x289af10, RVA_SetAnchorMax = 0x289ae80, RVA_SetPivot = 0x289b5e0, RVA_SetSizeDelta = 0x289b670; // void (RectTransform*, Vector2, MI*)
static constexpr size_t kSlSortIcons = 0x170, kModeHeading = 5;
static constexpr int kColumns = 6;  // name, joinable, locked, players, spectators, mode: the game's order
static constexpr size_t kButtonOnClick = 0x100, kTranslateOriginal = 0x20, kTranslateText = 0x28;
static constexpr size_t kClassImage = 0x00, kClassParent = 0x58;
static constexpr float kHeadingHeight = 50, kHeadingPadding = 20, kHeadingLeft = 5;

// Puts a word in a heading, in the game's language where it has a translation; returns how wide it is.
static float set_heading(Il2CppObject* translate, std::u16string_view word) {
    p_wbarrier(translate, (void**)((uint8_t*)translate + kTranslateOriginal), p_string_new_utf16(word.data(), (int32_t)word.size()));
    ((MenuUpdateFn)(g_base + RVA_TranslateText))(translate, nullptr);
    Il2CppObject* text = at<Il2CppObject*>(translate, kTranslateText);
    float width = unity_alive(text) ? ((float (*)(Il2CppObject*, void*))(g_base + RVA_PreferredWidth))(text, nullptr) : 0;
    return std::clamp(width, 80.0f, 300.0f);
}

// The heading of a column: what its sorting arrow is in.
static Il2CppObject* heading_of(Il2CppObject* menu, int column) {
    void* icons = at<void*>(menu, kSlSortIcons);
    Il2CppObject* icon = icons && column < at<int32_t>(icons, 0x18) ? at<Il2CppObject*>(icons, 0x20 + 8 * column) : nullptr;
    if (!unity_alive(icon)) return nullptr;
    Il2CppObject* heading = ((ObjFn)(g_base + RVA_GetParent))(((ObjFn)(g_base + RVA_GameObjectGetTransform))(icon, nullptr), nullptr);
    return unity_alive(heading) ? heading : nullptr;
}

static Il2CppObject* make_refresh_button(Il2CppObject* menu) {
    void* icons = at<void*>(menu, kSlSortIcons);
    Il2CppObject* icon = icons && at<int32_t>(icons, 0x18) > (int)kModeHeading ? at<Il2CppObject*>(icons, 0x20 + 8 * kModeHeading) : nullptr;
    void* ui = nullptr;  // UnityEngine.UI, where one of the text's base classes lives
    Il2CppObject* noServers = at<Il2CppObject*>(menu, kSlNoServerText);
    for (void* c = noServers ? noServers->klass : nullptr; c && !ui; c = at<void*>(c, kClassParent))
        if (!strcmp(il2cpp.class_get_name(c), "MaskableGraphic")) ui = at<void*>(c, kClassImage);
    void* buttonClass = ui ? p_class_from_name(ui, "UnityEngine.UI", "Button") : nullptr;
    void* translateClass = p_class_from_name(at<void*>(menu->klass, kClassImage), "", "TranslateTextMeshPro");
    if (!unity_alive(icon) || !buttonClass || !translateClass || !p_string_new_utf16) return nullptr;

    auto transform = [](Il2CppObject* go) { return ((ObjFn)(g_base + RVA_GameObjectGetTransform))(go, nullptr); };
    auto parent = [](Il2CppObject* t) { return ((ObjFn)(g_base + RVA_GetParent))(t, nullptr); };
    auto part = [](Il2CppObject* t, void* cls) {
        return ((Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, bool, void*))(g_base + RVA_GetComponentInChildren))(t, p_type_get_object(p_class_get_type(cls)), true, nullptr);
    };
    Il2CppObject* heading = parent(transform(icon));
    Il2CppObject* headingRow = unity_alive(heading) ? parent(heading) : nullptr;
    if (!unity_alive(headingRow) || !unity_alive(part(heading, buttonClass)) || !unity_alive(part(heading, translateClass))) return nullptr;

    Il2CppObject* go = ((Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, bool, void*))(g_base + RVA_Instantiate))(game_GetGameObject(heading, nullptr), headingRow, false, nullptr);
    if (!unity_alive(go)) return nullptr;
    Il2CppObject* rect = transform(go);
    // The copy would sort by mode when clicked: give it a click event of its own, with nothing in it.
    Il2CppObject* button = part(rect, buttonClass);
    Il2CppObject* oldEvent = at<Il2CppObject*>(button, kButtonOnClick);
    auto take_over = [&](Il2CppObject* b) {
        Il2CppObject* noEvent = il2cpp.object_new(oldEvent->klass);
        ((MenuUpdateFn)(g_base + RVA_ClickedEventCtor))(noEvent, nullptr);
        p_wbarrier(b, (void**)((uint8_t*)b + kButtonOnClick), noEvent);
    };
    take_over(button);
    // FST does the sorting for the headings themselves too
    for (int i = 0; i < kColumns; i++) {
        Il2CppObject* h = heading_of(menu, i);
        Il2CppObject* b = h ? part(h, buttonClass) : nullptr;
        if (unity_alive(b)) take_over(b);
    }
    // Its first child is the sorting arrow
    game_SetActive(game_GetGameObject(((Il2CppObject* (*)(Il2CppObject*, int, void*))(g_base + RVA_GetChild))(rect, 0, nullptr), nullptr), false, nullptr);

    float width = set_heading(part(rect, translateClass), u"Refresh");
    auto set = [&](uintptr_t rva, Vec2 v) { ((void (*)(Il2CppObject*, Vec2, void*))(g_base + rva))(rect, v, nullptr); };
    set(RVA_SetAnchorMin, {0, 0.5f});
    set(RVA_SetAnchorMax, {0, 0.5f});
    set(RVA_SetPivot, {0, 0.5f});
    set(RVA_SetSizeDelta, {width + kHeadingPadding, kHeadingHeight});
    set(RVA_SetAnchoredPosition, {kHeadingLeft, 0});

    // The game says "Mode" on the headings that sort by name and by joinable too: its own mistake.
    static const char16_t* const kRight[] = {u"Server", u"Joinable"};
    for (int i = 0; i < 2; i++) {
        Il2CppObject* wrongIcon = at<Il2CppObject*>(icons, 0x20 + 8 * i);
        Il2CppObject* wrong = unity_alive(wrongIcon) ? parent(transform(wrongIcon)) : nullptr;
        Il2CppObject* words = unity_alive(wrong) ? part(wrong, translateClass) : nullptr;
        if (!unity_alive(words)) continue;
        float w = set_heading(words, kRight[i]);
        ((void (*)(Il2CppObject*, Vec2, void*))(g_base + RVA_SetSizeDelta))(wrong, {w + kHeadingPadding, kHeadingHeight}, nullptr);
    }
    return rect;
}

// The button of the list that's open now; made once for each time the game loads its menus. The handle
// keeps the button's managed side alive, so it can't be mistaken for gone while it's on screen.
static Il2CppObject* refresh_button(Il2CppObject* menu) {
    static uint32_t handle;
    static Il2CppObject* madeFor;
    static const auto keep = (decltype(p_gchandle_new))GetProcAddress((HMODULE)g_base, "il2cpp_gchandle_new");
    if (!keep) return nullptr;
    Il2CppObject* rect = handle ? p_gchandle_get_target(handle) : nullptr;
    if (madeFor == menu && (!handle || unity_alive(rect))) return rect;
    if (handle && p_gchandle_free) p_gchandle_free(handle);
    madeFor = menu;
    rect = make_refresh_button(menu);
    handle = rect ? keep(rect, false) : 0;
    logf(rect ? "server list: refresh button added" : "server list: couldn't add the refresh button");
    return rect;
}

// ---- sorting by several columns
// The game sorts by one column at a time and forgets it on a refresh. FST keeps the columns in the order
// they were clicked: the first decides, the next one orders the servers that are equal in it, and so on.
// Clicking a heading adds its column, a second click turns it around, a third takes it out. The blue
// fret still goes through single columns. The list is put in order again whenever servers are added.
static constexpr uintptr_t RVA_StringCompareTo = 0x1980a50;     // int (String*, String*, MI*): the game's own comparison of names
static constexpr uintptr_t RVA_SetRotation = 0x28a1df0;         // void (Transform*, Quaternion*, MI*)
static constexpr uintptr_t RVA_Rotate = 0x28a0930;              // void (Transform*, float x, float y, float z, MI*)
static constexpr size_t kSlSort = 0x190, kSlReversed = 0x194, kSlArrowRotation = 0x198;
static constexpr size_t kServerName = 0x10, kServerPlayers = 0x20, kServerSpectators = 0x24, kServerLocked = 0x30,
                        kServerMode = 0x34, kServerJoinable = 0x38;
enum Column { kByName, kByJoinable, kByLocked, kByPlayers, kBySpectators, kByMode };

struct SortKey { int column; bool descending; };
static std::vector<SortKey> g_sort;  // kept until the game closes

static int compare_servers(Il2CppObject* a, Il2CppObject* b, int column) {
    auto order = [&](auto x, auto y) { return (x > y) - (x < y); };
    switch (column) {
    case kByName: {
        Il2CppObject *x = at<Il2CppObject*>(a, kServerName), *y = at<Il2CppObject*>(b, kServerName);
        return x && y ? ((int (*)(Il2CppObject*, Il2CppObject*, void*))(g_base + RVA_StringCompareTo))(x, y, nullptr) : order(x != nullptr, y != nullptr);
    }
    case kByJoinable: return order(at<uint8_t>(a, kServerJoinable), at<uint8_t>(b, kServerJoinable));
    case kByLocked: return order(at<uint8_t>(a, kServerLocked), at<uint8_t>(b, kServerLocked));
    case kByPlayers: return order(at<int32_t>(a, kServerPlayers), at<int32_t>(b, kServerPlayers));
    case kBySpectators: return order(at<int32_t>(a, kServerSpectators), at<int32_t>(b, kServerSpectators));
    default: return order(at<int32_t>(a, kServerMode), at<int32_t>(b, kServerMode));
    }
}

static bool server_before(Il2CppObject* a, Il2CppObject* b) {
    for (const SortKey& k : g_sort)
        if (int c = compare_servers(a, b, k.column)) return k.descending ? c > 0 : c < 0;
    return false;
}

static std::string sort_text() {
    static const char* const names[kColumns] = {"name", "joinable", "locked", "players", "spectators", "mode"};
    std::string s;
    for (const SortKey& k : g_sort) s += (s.empty() ? "" : ", then ") + std::string(names[k.column]) + (k.descending ? " (high to low)" : " (low to high)");
    return s.empty() ? "none" : s;
}

static void click_heading(int column) {
    auto k = std::find_if(g_sort.begin(), g_sort.end(), [&](const SortKey& s) { return s.column == column; });
    // The end people look for comes first: joinable servers, the most players
    const bool start = column == kByJoinable || column == kByPlayers || column == kBySpectators;
    // Joinable goes in front of the others whenever it's added, so the other columns order the joinable servers
    if (k == g_sort.end()) g_sort.insert(column == kByJoinable ? g_sort.begin() : g_sort.end(), {column, start});
    else if (k->descending == start) k->descending = !start;
    else g_sort.erase(k);
}

// The arrows on the headings, and what the game takes for its own sorting (blue goes on from there).
static void show_sort(Il2CppObject* menu) {
    void* icons = at<void*>(menu, kSlSortIcons);
    for (int i = 0; icons && i < std::min(kColumns, at<int32_t>(icons, 0x18)); i++) {
        Il2CppObject* icon = at<Il2CppObject*>(icons, 0x20 + 8 * i);
        if (!unity_alive(icon)) continue;
        auto k = std::find_if(g_sort.begin(), g_sort.end(), [&](const SortKey& s) { return s.column == i; });
        game_SetActive(icon, k != g_sort.end(), nullptr);
        if (k == g_sort.end()) continue;
        struct alignas(16) Quat { float v[4]; } q = {};
        std::copy_n((const float*)((uint8_t*)menu + kSlArrowRotation), 4, q.v);
        Il2CppObject* t = ((ObjFn)(g_base + RVA_GameObjectGetTransform))(icon, nullptr);
        ((void (*)(Il2CppObject*, Quat*, void*))(g_base + RVA_SetRotation))(t, &q, nullptr);
        if (k->descending) ((void (*)(Il2CppObject*, float, float, float, void*))(g_base + RVA_Rotate))(t, 0, 0, 180, nullptr);
    }
    put<int32_t>(menu, kSlSort, g_sort.empty() ? -1 : g_sort[0].column);
    put<uint8_t>(menu, kSlReversed, 0);
}

// Blue pressed or held, or the game forgot the sorting (a refresh, or the list was opened).
// True if the list needs sorting again.
static bool follow_game_sort(Il2CppObject* menu) {
    int now = at<int32_t>(menu, kSlSort), mine = g_sort.empty() ? -1 : g_sort[0].column;
    bool turned = at<uint8_t>(menu, kSlReversed) != 0;
    if (now == mine && !turned) return false;
    if (now >= 0 && now < kColumns) {
        if (now != mine) g_sort = {{now, false}};
        else g_sort[0].descending = !g_sort[0].descending;
        logf("server list: sorted by %s (blue)", sort_text().c_str());
    }
    show_sort(menu);
    return true;
}

static void sort_servers(Il2CppObject* items, int count) {
    Il2CppObject** first = (Il2CppObject**)((uint8_t*)items + 0x20);
    std::vector<Il2CppObject*> sorted(first, first + count);
    if (g_sort.empty() || std::find(sorted.begin(), sorted.end(), nullptr) != sorted.end()) return;
    std::stable_sort(sorted.begin(), sorted.end(), server_before);
    // They're all still in the list's own array while this runs, so none of them can be collected
    for (int i = 0; i < count; i++) if (first[i] != sorted[i]) p_wbarrier(items, (void**)&first[i], sorted[i]);
}

// Servers come and go and get sorted while the list is open. A click right after the servers from some
// place on changed was aimed at what was there before, so it doesn't count.
struct ListChanges {
    std::vector<void*> servers;
    size_t from = 0;
    ULONGLONG at = 0;
    bool same(void** now, size_t count) const { return count == servers.size() && std::equal(servers.begin(), servers.end(), now); }
    void update(void** now, size_t count, ULONGLONG time) {
        size_t same = 0, most = std::min(count, servers.size());
        while (same < most && servers[same] == now[same]) same++;
        if (same == count && same == servers.size()) return;
        from = time - at < kListSettleMs ? std::min(from, same) : same;
        at = time;
        servers.assign(now, now + count);
    }
    bool settled(size_t index, ULONGLONG time) const { return index < from || time - at >= kListSettleMs; }
};

// ---- no highlight while the mouse is off the list
// The menu still knows its highlighted row. It's only drawn without one, until the mouse is back on the
// list or the guitar, controller or keyboard moves. Green shows it again first, instead of joining a
// server that isn't marked.
static struct { Il2CppObject* menu; int first, row; bool drawing; } g_dim;
static Vec2 g_listPoint, g_fretPoint{-1000, -1000};  // the mouse, and where it was when the frets brought the highlight back
static constexpr float kFretNudge = 20;              // pixels: a bump of the desk while playing guitar isn't a move away
static MenuUpdateFn orig_ListDraw, orig_ListGreen;

static void show_bar(Il2CppObject* menu, bool show) {
    Il2CppObject* bar = at<Il2CppObject*>(menu, kSlBar);
    if (unity_alive(bar)) game_SetActive(game_GetGameObject(bar, nullptr), show && at<int32_t>(menu, kSlCount) > 0, nullptr);
}

static void hk_ListDraw(Il2CppObject* menu, void* mi) {
    if (g_dim.menu != menu) return orig_ListDraw(menu, mi);
    const int first = at<int32_t>(menu, kMenuScroll), row = at<int32_t>(menu, kMenuRow);
    if (!g_dim.drawing && (first != g_dim.first || row != g_dim.row)) {  // the frets moved it
        g_dim.menu = nullptr;
        g_fretPoint = g_listPoint;
        show_bar(menu, true);
        return orig_ListDraw(menu, mi);
    }
    struct PutBack {  // also when the game's drawing fails halfway
        Il2CppObject* menu; int row;
        ~PutBack() {
            if (at<int32_t>(menu, kSlCount) == 0) row = 0;  // an empty list goes back to its top
            put<int32_t>(menu, kMenuRow, row);
            g_dim.first = at<int32_t>(menu, kMenuScroll);
            g_dim.row = row;
        }
    } putBack{menu, row};
    put<int32_t>(menu, kMenuRow, -1);
    show_bar(menu, false);
    orig_ListDraw(menu, mi);
}

struct OwnDrawing {  // FST moved the list, not the frets
    OwnDrawing() { g_dim.drawing = true; }
    ~OwnDrawing() { g_dim.drawing = false; }
};

static void draw_list(Il2CppObject* menu) {
    OwnDrawing own;
    call_slot(menu, kSlotDraw);
}

static void dim_list(Il2CppObject* menu, bool dim) {
    if ((g_dim.menu == menu) == dim) return;
    g_dim.menu = dim ? menu : nullptr;
    if (!dim) show_bar(menu, true);
    draw_list(menu);
}

static void hk_ListGreen(Il2CppObject* menu, void* mi) {
    if (g_dim.menu != menu) return orig_ListGreen(menu, mi);
    g_fretPoint = g_listPoint;
    dim_list(menu, false);
}

// The game calls both through the class's table of functions, so that's where FST's go.
static void take_list_functions(Il2CppObject* menu) {
    if (g_listClass) return;
    orig_ListDraw = (MenuUpdateFn)menu_slot(menu, kSlotDraw);
    orig_ListGreen = (MenuUpdateFn)menu_slot(menu, kSlotGreen);
    g_listClass = menu->klass;
    put<void*>(menu->klass, kVtable + 16 * kSlotDraw, (void*)hk_ListDraw);
    put<void*>(menu->klass, kVtable + 16 * kSlotGreen, (void*)hk_ListGreen);
}

// After the game's own update of a menu, on the game's main thread.
static void server_list_mouse(Il2CppObject* menu) {
    if (!is_server_list(menu)) return;
    if (!g_listMouse) { dim_list(menu, false); return; }  // switched off while the mouse had put the highlight out
    static ULONGLONG lastSeen, frontSince;
    static ListChanges changes;
    static float notches;
    ULONGLONG now = GetTickCount64();
    bool opened = now - lastSeen > 500;  // the first frame of the list, or the first in a while
    lastSeen = now;
    take_list_functions(menu);
    if (!on_screen(menu)) return;
    if (opened) dim_list(menu, false);
    Il2CppObject* finder = at<Il2CppObject*>(menu, kSlFinder);
    void* list = finder ? at<void*>(finder, kFinderServers) : nullptr;
    Il2CppObject* items = list ? at<Il2CppObject*>(list, 0x10) : nullptr;
    if (!items) return;
    const int servers = at<int32_t>(list, 0x18);
    void** entries = (void**)((uint8_t*)items + 0x20);
    Il2CppObject* refresh = refresh_button(menu);

    // Put the list in order, keeping the highlight on its server (at the top, it stays at the top)
    auto put_in_order = [&](bool followServer) {
        const int shown = at<int32_t>(menu, kMenuScroll) + at<int32_t>(menu, kMenuRow);
        void* chosen = followServer && shown > 0 && shown < (int)changes.servers.size() ? changes.servers[shown] : nullptr;
        sort_servers(items, servers);
        changes.update(entries, (size_t)servers, now);
        int to = chosen ? (int)(std::find(entries, entries + servers, chosen) - entries) : shown;
        if (to != shown && to < servers) {
            int first = std::clamp(to - at<int32_t>(menu, kMenuRow), 0, std::max(0, at<int32_t>(menu, kMenuLastFirst)));
            put<int32_t>(menu, kMenuScroll, first);
            put<int32_t>(menu, kMenuRow, to - first);
        }
        draw_list(menu);
    };
    if (follow_game_sort(menu)) put_in_order(false);
    else if (!changes.same(entries, (size_t)servers)) put_in_order(true);

    if (!window_is_ours()) { frontSince = 0; return; }
    if (!frontSince) frontSince = now;
    if (screen_is_fading()) return;
    ListMouse m = list_mouse();
    bool moved = !opened && (m.x != g_listPoint.x || m.y != g_listPoint.y);
    g_listPoint = {m.x, m.y};
    if (opened) notches = 0;
    if (moved) ((void (*)(bool, void*))(g_base + RVA_SetCursorVisible))(true, nullptr);
    if (servers > 0 && (moved || m.wheel != 0 || m.pressed)) {
        if (row_at(menu, servers, {m.x, m.y}) >= 0) { g_fretPoint = {-1000, -1000}; dim_list(menu, false); }
        else if (moved && std::hypot(m.x - g_fretPoint.x, m.y - g_fretPoint.y) > kFretNudge) dim_list(menu, true);
    }
    // Not the click that brought the window to the front, and only where the frets would work too
    const bool clicked = m.pressed && now - frontSince >= kListSettleMs && !at<uint8_t>(menu, kMenuNoControls);
    if (clicked && refresh && rect_contains(refresh, {m.x, m.y}, list_camera(menu))) {
        logf(at<uint8_t>(menu, kSlSearching) ? "server list: refresh clicked, but it's still searching" : "server list: refresh clicked");
        OwnDrawing own;
        call_slot(menu, kSlotYellow);
        follow_game_sort(menu);
        return;
    }
    if (m.pressed && refresh && now - frontSince >= kListSettleMs)
        for (int i = 0; i < kColumns; i++) {
            Il2CppObject* heading = heading_of(menu, i);
            if (!heading || !rect_contains(heading, {m.x, m.y}, list_camera(menu))) continue;
            click_heading(i);
            logf("server list: sorted by %s", sort_text().c_str());
            show_sort(menu);
            put_in_order(false);
            return;
        }
    if (servers <= 0 || (!moved && m.wheel == 0 && !m.pressed)) return;

    int first = at<int32_t>(menu, kMenuScroll), row = at<int32_t>(menu, kMenuRow);
    const int wasFirst = first, wasRow = row;
    notches += m.wheel * kRowsPerNotch;
    int steps = (int)notches;
    notches -= (float)steps;
    first = std::clamp(first - steps, 0, std::max(0, at<int32_t>(menu, kMenuLastFirst)));
    put<int32_t>(menu, kMenuScroll, first);
    int under = row_at(menu, servers, {m.x, m.y});
    if (under >= 0) row = under;
    else if (first != wasFirst) {  // away from the list: the same server stays highlighted while it's in view
        void* rows = at<void*>(menu, kSlRows);
        int last = std::min(rows ? at<int32_t>(rows, 0x18) : 1, servers - first) - 1;
        row = std::clamp(row + wasFirst - first, 0, std::max(0, last));
    }
    if (first != wasFirst || row != wasRow) {
        put<int32_t>(menu, kMenuRow, row);
        draw_list(menu);
    }
    if (!clicked || under < 0) return;
    if (!changes.settled((size_t)(first + under), now)) { logf("server list: click ignored, the list had just changed"); return; }
    logf("server list: server %d of %d clicked", first + under + 1, servers);
    call_slot(menu, kSlotGreen);
}
