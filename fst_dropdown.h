// Settings by mouse: a click flips a checkbox, and a click on a dropdown opens a list to choose from.
//
// The game has no lists: its "dropdowns" are a box with the current choice, stepped through with up and
// down. The list is made of copies of that box. Its words come from the game too: with the setting closed,
// each value is put in for a moment, the menu asked to show it, and the box read, so nothing is applied or
// saved until a choice is clicked. Then FST opens the setting, sets it and closes it, as green would.
#pragma once

static constexpr uintptr_t RVA_GetPosition = 0x28a17c0;          // void (Transform*, Vector3* out, MI*)
static constexpr uintptr_t RVA_InversePoint = 0x28a0490;         // Vector3* (Vector3* out, Transform*, Vector3*, MI*)
static constexpr uintptr_t RVA_GetText = 0x282a600;              // string (TMP_Text*, MI*)
static constexpr uintptr_t RVA_SetText = 0x282c0b0;              // void (TMP_Text*, string, MI*)
static constexpr uintptr_t RVA_DestroyObject = 0x2895cc0;        // void (Object, MI*)
static constexpr size_t kSlotSetColor = 23;                      // Graphic: void (Color*)
static constexpr size_t kSlotChanged = 56, kSlotShowSetting = 60, kSlotGetSetting = 61;  // BaseSettingMenu
static constexpr size_t kSetDropdowns = 0x148, kSetToggles = 0x150, kStepBy = 0x30;
static constexpr size_t kVideoResolutions = 0x188, kVideoResolution = 0x190, kVideoDisplays = 0x198, kVideoDisplay = 0x1dc;
static constexpr int kListRows = 8, kListMost = 4000;
static constexpr float kListRowHeight = 50, kListEdge = 6, kListBarWidth = 12;

struct Color { float r, g, b, a; };
static constexpr Color kListBack{0.10f, 0.10f, 0.10f, 1}, kListPicked{0.82f, 0.83f, 0.84f, 1}, kListClear{0, 0, 0, 0},
                       kListWords{0.88f, 0.88f, 0.88f, 1}, kListPickedWords{0.12f, 0.12f, 0.12f, 1}, kListThumb{0.75f, 0.75f, 0.75f, 1};

// One of the menu's controls, by where it is: the game's lists of them don't say which row each is on.
static Il2CppObject* control_on_row(Il2CppObject* menu, size_t list, int row) {
    Il2CppObject* bar = array_item(at<void*>(menu, kMenuBackgrounds), row);
    if (!unity_alive(bar)) return nullptr;
    Il2CppObject *camera = camera_of(bar), *rect = transform_of(bar);
    void* all = at<void*>(menu, list);
    for (int i = 0; i < array_size(all); i++) {
        Il2CppObject* c = array_item(all, i);
        if (!unity_alive(c) || !on_screen(c)) continue;
        Vec2 end[2];
        slider_ends(c, camera, end);
        if (rect_contains(rect, {(end[0].x + end[1].x) / 2, (end[0].y + end[1].y) / 2}, camera)) return c;
    }
    return nullptr;
}

// ---- a setting's value
struct Setting { Il2CppObject* menu = nullptr; Il2CppObject* name = nullptr; Il2CppObject* stepper = nullptr; int32_t* value = nullptr; int lo = 0, hi = 0, by = 1; };

static bool find_setting(Il2CppObject* menu, int row, Setting& s) {
    s = {menu, array_item(at<void*>(menu, kMenuStrings), row + at<int32_t>(menu, kMenuScroll))};
    if (!s.name) return false;
    const size_t slot = kVtable + 16 * kSlotGetSetting;
    s.stepper = ((Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, void*))at<void*>(menu->klass, slot))(menu, s.name, at<void*>(menu->klass, slot + 8));
    if (s.stepper) {
        s.value = (int32_t*)((uint8_t*)s.stepper + kStepValue);
        s.lo = at<int32_t>(s.stepper, kStepMin);
        s.hi = at<int32_t>(s.stepper, kStepMax);
        s.by = std::max(1, at<int32_t>(s.stepper, kStepBy));
        return s.hi > s.lo;
    }
    // Two aren't stored as settings: the video page keeps a list for each and where it is in it
    if (strcmp(il2cpp.class_get_name(menu->klass), "VideoSettingsMenu")) return false;
    const std::u16string_view name((const char16_t*)((uint8_t*)s.name + 0x14), (size_t)at<int32_t>(s.name, 0x10));
    const bool screen = name == u"Display";
    if (!screen && name != u"Resolution") return false;
    void* list = at<void*>(menu, screen ? kVideoDisplays : kVideoResolutions);
    s.value = (int32_t*)((uint8_t*)menu + (screen ? kVideoDisplay : kVideoResolution));
    s.hi = list ? at<int32_t>(list, 0x18) - 1 : 0;
    return s.hi > 0;
}

static void show_setting(const Setting& s) {
    const size_t slot = kVtable + 16 * kSlotShowSetting;
    ((void (*)(Il2CppObject*, Il2CppObject*, void*))at<void*>(s.menu->klass, slot))(s.menu, s.name, at<void*>(s.menu->klass, slot + 8));
}

// Open the setting, change it, close it. The menu's own functions apply it and say what they have to say.
static void set_setting(Setting s, int row, int value, Il2CppObject* player) {
    choose_row(s.menu, row);
    press(s.menu, player, kSlotGreen);
    if (!at<void*>(s.menu, kMenuOpenSetting)) { logf("menu mouse: the setting didn't open"); return; }
    *s.value = value;
    call_slot(s.menu, kSlotChanged);
    press(s.menu, player, kSlotGreen);
}

static bool flip_checkbox(Il2CppObject* menu, int row, Il2CppObject* player) {
    Setting s;
    if (!control_on_row(menu, kSetToggles, row) || !find_setting(menu, row, s) || !s.stepper || s.hi - s.lo != 1) return false;
    const int to = *s.value == s.hi ? s.lo : s.hi;
    logf("menu mouse: %s: row %d switched %s", il2cpp.class_get_name(menu->klass), row + 1, to == s.hi ? "on" : "off");
    set_setting(s, row, to, player);
    return true;
}

// ---- the list
struct ListChoice { int value; std::u16string word; };
struct ListPart { uint32_t rect = 0, image = 0, text = 0; };  // handles: they keep the managed side alive while it's shown
static struct {
    Il2CppObject* menu = nullptr;  // whose list is open; null when none is
    int last = 0;                  // the last frame it was seen in
    int row = 0, first = 0, hot = 0;
    bool dragging = false;
    std::vector<ListChoice> choices;
    std::vector<ListPart> parts;   // the back, then the rows, then the scroll bar if there is one
    int rows() const { return std::min((int)choices.size(), kListRows); }
    bool scrolls() const { return (int)choices.size() > kListRows; }
} g_list;

static Il2CppObject* held(uint32_t handle) {
    Il2CppObject* o = handle ? p_gchandle_get_target(handle) : nullptr;
    return unity_alive(o) ? o : nullptr;
}

static void close_list() {
    static const auto let_go = (void (*)(uint32_t))GetProcAddress((HMODULE)g_base, "il2cpp_gchandle_free");
    for (ListPart& p : g_list.parts) {
        if (Il2CppObject* rect = held(p.rect)) {
            Il2CppObject* go = game_GetGameObject(rect, nullptr);
            game_SetActive(go, false, nullptr);  // Destroy waits for the end of the frame
            ((void (*)(Il2CppObject*, void*))(g_base + RVA_DestroyObject))(go, nullptr);
        }
        for (uint32_t h : {p.rect, p.image, p.text}) if (h && let_go) let_go(h);
    }
    g_list = {};
}

static void set_color(Il2CppObject* graphic, Color c) {
    const size_t slot = kVtable + 16 * kSlotSetColor;
    if (graphic) ((void (*)(Il2CppObject*, Color*, void*))at<void*>(graphic->klass, slot))(graphic, &c, at<void*>(graphic->klass, slot + 8));
}

static void place(Il2CppObject* rect, float x, float y, float w, float h) {
    auto set = [&](uintptr_t rva, Vec2 v) { ((void (*)(Il2CppObject*, Vec2, void*))(g_base + rva))(rect, v, nullptr); };
    set(RVA_SetAnchorMin, {0.5f, 0.5f});
    set(RVA_SetAnchorMax, {0.5f, 0.5f});
    set(RVA_SetPivot, {0.5f, 0.5f});
    set(RVA_SetSizeDelta, {w, h});
    Vec3 p{x, y, 0};
    ((void (*)(Il2CppObject*, Vec3*, void*))(g_base + RVA_SetLocalPosition))(rect, &p, nullptr);
}

struct ListBox { float x, y, w, top; };  // in the menu's own coordinates; top of the first row
static ListBox g_listBox;

static void draw_list() {
    const int rows = g_list.rows(), all = (int)g_list.choices.size();
    for (int i = 0; i < rows; i++) {
        const ListPart& p = g_list.parts[(size_t)i + 1];
        const int n = g_list.first + i;
        const bool hot = n == g_list.hot;
        set_color(held(p.image), hot ? kListPicked : kListClear);
        Il2CppObject* text = held(p.text);
        if (!text) continue;
        const std::u16string& word = g_list.choices[(size_t)n].word;
        ((void (*)(Il2CppObject*, void*, void*))(g_base + RVA_SetText))(text, p_string_new_utf16(word.data(), (int32_t)word.size()), nullptr);
        set_color(text, hot ? kListPickedWords : kListWords);
    }
    if (!g_list.scrolls()) return;
    if (Il2CppObject* thumb = held(g_list.parts.back().rect)) {
        const float track = kListRowHeight * (float)rows, h = std::max(30.0f, track * (float)rows / (float)all);
        const float down = (track - h) * (float)g_list.first / (float)(all - rows);
        place(thumb, g_listBox.x + g_listBox.w / 2 - kListBarWidth / 2 - kListEdge, g_listBox.top - down - h / 2, kListBarWidth, h);
    }
}

static bool open_list(Il2CppObject* menu, int row) {
    static const auto keep = (decltype(p_gchandle_new))GetProcAddress((HMODULE)g_base, "il2cpp_gchandle_new");
    Il2CppObject* text = control_on_row(menu, kSetDropdowns, row);
    Setting s;
    if (!keep || !text || !p_string_new_utf16 || !find_setting(menu, row, s)) return false;
    auto parent = [](Il2CppObject* t) { return ((ObjFn)(g_base + RVA_GetParent))(t, nullptr); };
    Il2CppObject *box = parent(transform_of(text)), *whole = transform_of(menu);
    void* imageClass = nullptr;  // the row's bar is one
    if (Il2CppObject* bar = array_item(at<void*>(menu, kMenuBackgrounds), row)) imageClass = bar->klass;
    if (!unity_alive(box) || !unity_alive(whole) || !imageClass) return false;

    close_list();
    // What each value is called
    put<void*>(menu, kSetStepper, nullptr);  // left behind by red; with it set, showing a value would also preview it
    const int now = *s.value;
    int current = 0;
    std::vector<ListChoice> choices;
    {
        struct PutBack { const Setting& s; int v; ~PutBack() { *s.value = v; } } putBack{s, now};
        for (int v = s.lo; v <= s.hi && (int)choices.size() < kListMost; v += s.by) {
            *s.value = v;
            show_setting(s);
            Il2CppObject* word = ((ObjFn)(g_base + RVA_GetText))(text, nullptr);
            const int length = word ? at<int32_t>(word, 0x10) : 0;
            if (length <= 0) continue;
            std::u16string w((const char16_t*)((uint8_t*)word + 0x14), (size_t)length);
            // Values that mean the same as the one before are the same choice (stepping 2, 4, 6, 8 for MSAA)
            if (s.stepper && !choices.empty() && choices.back().word == w) { if (v == now) choices.back().value = v; }
            else choices.push_back({v, std::move(w)});
            if (v == now) current = (int)choices.size() - 1;
        }
    }
    show_setting(s);
    if (choices.size() < 2) return false;

    g_list.menu = menu;
    g_list.last = ((int (*)(void*))(g_base + RVA_FrameCount))(nullptr);
    g_list.row = row;
    g_list.choices = std::move(choices);
    g_list.hot = current;
    const int rows = g_list.rows(), all = (int)g_list.choices.size();
    g_list.first = std::clamp(current - rows / 2, 0, all - rows);

    // Under the box, or over it where there's no room below
    struct { float x, y, w, h; } b{}, m{};
    ((void (*)(Il2CppObject*, void*, void*))(g_base + RVA_GetRect))(box, &b, nullptr);
    ((void (*)(Il2CppObject*, void*, void*))(g_base + RVA_GetRect))(whole, &m, nullptr);
    Vec3 local{b.x + b.w / 2, b.y + b.h / 2, 0}, world{}, at_{};
    ((void (*)(Il2CppObject*, Vec3*, Vec3*, void*))(g_base + RVA_TransformPoint))(box, &local, &world, nullptr);
    ((Vec3* (*)(Vec3*, Il2CppObject*, Vec3*, void*))(g_base + RVA_InversePoint))(&at_, whole, &world, nullptr);
    const float height = kListRowHeight * (float)rows + 2 * kListEdge;
    float top = at_.y - b.h / 2 - 2;
    if (top - height < m.y) top = at_.y + b.h / 2 + 2 + height;
    if (top > m.y + m.h) top = std::max(m.y + height, std::min(top, m.y + m.h));
    g_listBox = {at_.x, top - height / 2, b.w, top - kListEdge};

    Il2CppObject* boxObject = game_GetGameObject(box, nullptr);
    auto add = [&](float x, float y, float w, float h, Color color, bool words) {
        Il2CppObject* go = ((Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, bool, void*))(g_base + RVA_Instantiate))(boxObject, whole, false, nullptr);
        if (!unity_alive(go)) return false;
        auto part = [](Il2CppObject* t, void* cls) {
            return ((Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, bool, void*))(g_base + RVA_GetComponentInChildren))(t, p_type_get_object(p_class_get_type(cls)), true, nullptr);
        };
        Il2CppObject* rect = ((ObjFn)(g_base + RVA_GameObjectGetTransform))(go, nullptr);
        g_list.parts.push_back({keep(rect, false)});
        ListPart& p = g_list.parts.back();
        Il2CppObject *image = part(rect, imageClass), *label = part(rect, text->klass);
        if (!unity_alive(image) || !unity_alive(label)) return false;
        p.image = keep(image, false);
        p.text = keep(label, false);
        place(rect, x, y, w, h);
        set_color(image, color);
        if (!words) game_SetActive(game_GetGameObject(label, nullptr), false, nullptr);
        return true;
    };
    bool ok = add(g_listBox.x, g_listBox.y, b.w, height, kListBack, false);
    const float side = g_list.scrolls() ? kListBarWidth + kListEdge : 0;
    for (int i = 0; ok && i < rows; i++)
        ok = add(g_listBox.x - side / 2, g_listBox.top - kListRowHeight * ((float)i + 0.5f), b.w - 2 * kListEdge - side, kListRowHeight, kListClear, true);
    if (ok && g_list.scrolls()) ok = add(0, 0, kListBarWidth, kListRowHeight, kListThumb, false);
    if (!ok) { logf("menu mouse: couldn't make the list"); close_list(); return false; }
    draw_list();
    logf("menu mouse: %s: row %d's list opened (%d choices)", il2cpp.class_get_name(menu->klass), row + 1, all);
    return true;
}

// How far down the list's rows a point is, 0 to 1.
static float down_list(Il2CppObject* back, Il2CppObject* camera, Vec2 point) {
    struct { float x, y, w, h; } r{};
    ((void (*)(Il2CppObject*, void*, void*))(g_base + RVA_GetRect))(back, &r, nullptr);
    float y[2];
    for (int i = 0; i < 2; i++) {
        Vec3 local{r.x + r.w / 2, i ? r.y : r.y + r.h, 0}, world{}, screen{};
        ((void (*)(Il2CppObject*, Vec3*, Vec3*, void*))(g_base + RVA_TransformPoint))(back, &local, &world, nullptr);
        if (camera) ((Vec3* (*)(Vec3*, Il2CppObject*, Vec3*, void*))(g_base + RVA_WorldToScreen))(&screen, camera, &world, nullptr);
        else screen = world;
        y[i] = screen.y;
    }
    return y[0] != y[1] ? std::clamp((point.y - y[0]) / (y[1] - y[0]), 0.0f, 1.0f) : 0;
}

// The mouse while a list is open: everything goes to the list.
static void list_mouse_input(Vec2 point, bool moved, bool pressed, bool held_, bool back, float wheel, Il2CppObject* player) {
    Il2CppObject* menu = g_list.menu;
    Il2CppObject* image = held(g_list.parts[0].image);
    if (back || !image) { close_list(); return; }
    Il2CppObject* camera = camera_of(image);
    const int rows = g_list.rows(), most = (int)g_list.choices.size() - rows, first = g_list.first, hot = g_list.hot;
    if (!held_) g_list.dragging = false;
    const bool inside = rect_contains(transform_of(image), point, camera);
    if (wheel != 0) {
        const int notch = (int)g_list.choices.size() > 40 ? 3 : 1;
        g_list.first = std::clamp(first - (int)std::lround(wheel) * notch, 0, most);
    }
    int over = -1;
    for (int i = 0; i < rows && over < 0; i++)
        if (Il2CppObject* r = held(g_list.parts[(size_t)i + 1].rect); r && rect_contains(r, point, camera)) over = g_list.first + i;
    if (pressed && inside && over < 0 && g_list.scrolls()) g_list.dragging = true;
    if (g_list.dragging) g_list.first = std::clamp((int)std::lround(down_list(transform_of(image), camera, point) * (float)most), 0, most);
    else if (over >= 0 && (moved || wheel != 0 || pressed)) g_list.hot = over;
    if (g_list.first != first || g_list.hot != hot) draw_list();
    if (!pressed || g_list.dragging) return;
    if (over < 0) { if (!inside) close_list(); return; }

    const int row = g_list.row, value = g_list.choices[(size_t)over].value;
    close_list();
    Setting s;
    if (!find_setting(menu, row, s) || value < s.lo || value > s.hi || value == *s.value) return;
    logf("menu mouse: %s: row %d set to choice %d", il2cpp.class_get_name(menu->klass), row + 1, over + 1);
    set_setting(s, row, value, player);
}
