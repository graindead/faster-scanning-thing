// fst_rescan.h: part of fst.cpp, split out only to keep files small. It is included by
// fst.cpp at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: F9 and requested rescans, online lobby rescans, the song-list upload and the song select refresh.

// ---------------------------------------------------------------- F9: rescan hotkey
// Settings > Scan Songs > Yes runs this (GeneralSettingsMenu coroutine, RVA 0x3972c0):
//   if (!songScan.isScanning)
//       songScan.scanCoroutine = songScan.StartCoroutine(songScan.ScanRoutine(true));
//   songScan.container.SetActive(true);
//   songScan.waitForFinish = true;
// The scan routine itself shows the progress screen, pauses menu music, runs
// the scan, reloads scores, refreshes song select and hides the screen again.
// F9 does the same three steps, from BaseMenu.Update (main thread, every
// frame while a menu is open), only while the game window has focus, no scan
// is running and the main menu or song select is on screen. (Not
// GlobalVariables.Update, which other mods may already hook.)
static constexpr uintptr_t RVA_BaseMenuUpdate = 0xa4d50;  // void (BaseMenu*, MI*); MainMenu and SongSelect call it
static const uint8_t kMenuUpdatePrologue[9] = {0x40, 0x53, 0x48, 0x81, 0xec, 0xb0, 0x00, 0x00, 0x00};  // push rbx; sub rsp, 0xb0
static constexpr uintptr_t RVA_SongScanTypeInfo = 0x3ce0d20;      // Il2CppClass* SongScan
static constexpr uintptr_t RVA_SongScanRoutine = 0x11f5c0;        // IEnumerator (SongScan*, bool full, MI*)
static constexpr uintptr_t RVA_StartCoroutine = 0x2894ae0;        // Coroutine (MonoBehaviour*, IEnumerator, MI*)
static constexpr uintptr_t RVA_GameObjectSetActive = 0x2892620;   // void (GameObject*, bool, MI*)
static constexpr uintptr_t RVA_FindObjectOfType = 0x28960a0;      // Object (Type, bool includeInactive, MI*)
static constexpr uintptr_t RVA_ComponentGetGameObject = 0x288fad0;   // GameObject (Component*, MI*)
static constexpr uintptr_t RVA_GameObjectActiveInHierarchy = 0x2892a20; // bool (GameObject*, MI*)
// SongScan fields
static constexpr size_t kSsIsScanning = 0x20, kSsCoroutine = 0x28, kSsSongSelect = 0x58,
                        kSsMainMenu = 0x60, kSsContainer = 0x68, kSsWaitForFinish = 0x70;
static constexpr size_t kUnityCachedPtr = 0x10;  // UnityEngine.Object.m_CachedPtr (0 once destroyed)

using MenuUpdateFn = void (*)(Il2CppObject*, void*);
using ObjFn = Il2CppObject* (*)(Il2CppObject*, void*);
using ObjBoolFn = Il2CppObject* (*)(Il2CppObject*, bool, void*);
using BoolGetFn = bool (*)(Il2CppObject*, void*);
using SetActiveFn = void (*)(Il2CppObject*, bool, void*);
using StartCoFn = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, void*);
static MenuUpdateFn orig_MenuUpdate;
static ObjBoolFn game_SongScanRoutine, game_FindObjectOfType;
static StartCoFn game_StartCoroutine;
static SetActiveFn game_SetActive;
static ObjFn game_GetGameObject;
static BoolGetFn game_ActiveInHierarchy;
static void* (*p_class_get_type)(void*);
static Il2CppObject* (*p_type_get_object)(void*);
static uint32_t (*p_gchandle_new_weakref)(Il2CppObject*, bool);
static Il2CppObject* (*p_gchandle_get_target)(uint32_t);
static void (*p_wbarrier)(Il2CppObject*, void**, void*);
static uint32_t g_songScanHandle;
static bool g_refreshPending;  // an F9 scan is running; refresh song select when it ends
static bool g_holdMenuMusic;   // that F9 scan was started in song select (see hk_MenuMusicPlay)
static bool g_f9Down;

static bool unity_alive(Il2CppObject* o) { return o && at<void*>(o, kUnityCachedPtr) != nullptr; }

static bool on_screen(Il2CppObject* component) {
    if (!unity_alive(component)) return false;
    Il2CppObject* go = game_GetGameObject(component, nullptr);
    return unity_alive(go) && game_ActiveInHierarchy(go, nullptr);
}

static Il2CppObject* find_song_scan() {
    Il2CppObject* ss = g_songScanHandle ? p_gchandle_get_target(g_songScanHandle) : nullptr;
    if (unity_alive(ss)) return ss;
    void* cls = *(void**)(g_base + RVA_SongScanTypeInfo);
    if (!cls) return nullptr;
    Il2CppObject* type = p_type_get_object(p_class_get_type(cls));
    if (!type) return nullptr;
    ss = game_FindObjectOfType(type, true, nullptr);
    if (!unity_alive(ss)) return nullptr;
    g_songScanHandle = p_gchandle_new_weakref(ss, false);
    return ss;
}

static bool window_is_ours() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// ---------------------------------------------------------------- F9 in an online lobby
// While connected to an online lobby, F9 also rescans (from any menu but the
// pause menu). The scan recomputes the stored song-list checksum; when it
// finishes and the checksum changed, FST re-sends it with the game's own
// sender (the one used when joining). The server, seeing a checksum it doesn't
// know, asks for the full list (ClientHashes) and the game answers on its own,
// so the lobby's shared song list updates without rejoining.
// FST_ONLINE_F9=0 turns this off.
static constexpr uintptr_t RVA_NetManagerTypeInfo = 0x3cd2300;  // CHNetManager; static field 0 = instance
static constexpr uintptr_t RVA_SongSyncTypeInfo = 0x3cae7c0;    // song-sync class; static field 0 = list checksum (16 bytes)
static constexpr uintptr_t RVA_SendChecksum = 0x2e6300;         // void (SongSync*, MI*): builds and sends Checksum
static constexpr size_t kClientSongSync = 0xb8;
// Song-sync object state (a fresh one, made on connect, has all three at 0):
static constexpr size_t kSyncHashesSent = 0x10;   // int: hashes sent so far (50 per ClientHashes message)
static constexpr size_t kSyncSongsReceived = 0x14; // int: AvailableSongs entries received back
static constexpr size_t kSyncSending = 0x18;      // bool: a ClientHashes transfer is running
static ULONGLONG g_onlineResendDeadline = 0;
static const bool g_onlineF9 = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"FST_ONLINE_F9", v, 4) && v[0] == L'0'); }();
static bool g_onlineScanPending = false;
static uint8_t g_checksumBefore[16];

// The game's network client, but only while CHNetManager says Connected (2).
static Il2CppObject* online_client() {
    void* cls = *(void**)(g_base + RVA_NetManagerTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    Il2CppObject* mgr = statics ? at<Il2CppObject*>(statics, 0) : nullptr;
    if (!unity_alive(mgr) || at<int32_t>(mgr, 0x38) != 2) return nullptr;
    return at<Il2CppObject*>(mgr, 0x28);
}

static const uint8_t* list_checksum() {
    void* cls = *(void**)(g_base + RVA_SongSyncTypeInfo);
    return cls ? at<const uint8_t*>(cls, 0xb8) : nullptr;
}

static Il2CppObject* online_song_sync() {
    Il2CppObject* client = online_client();
    return client ? at<Il2CppObject*>(client, kClientSongSync) : nullptr;
}

// Returns true when done (sent or nothing to do), false to try again next frame.
static bool online_resend_checksum() {
    Il2CppObject* sync = online_song_sync();
    if (!sync) { logf("F9 (online): no longer connected; nothing sent"); return true; }
    const uint8_t* now = list_checksum();
    if (now && memcmp(now, g_checksumBefore, 16) == 0) { logf("F9 (online): song list unchanged; nothing to send"); return true; }
    if (at<uint8_t>(sync, kSyncSending)) {   // the game is mid-transfer: let it finish first
        if (GetTickCount64() < g_onlineResendDeadline) return false;
        logf("F9 (online): a song-list transfer never finished; not re-sending");
        return true;
    }
    // Same starting state as a freshly connected session, then the game's own join-time send.
    *(int32_t*)((uint8_t*)sync + kSyncHashesSent) = 0;
    *(int32_t*)((uint8_t*)sync + kSyncSongsReceived) = 0;
    *(uint8_t*)((uint8_t*)sync + kSyncSending) = 0;
    ((void (*)(Il2CppObject*, void*))(g_base + RVA_SendChecksum))(sync, nullptr);
    logf("F9 (online): song list changed; sent it to the server");
    return true;
}

// ---------------------------------------------------------------- faster song-list upload
// While a ClientHashes transfer is running, the lobby's per-frame update calls
// a tiny pump (RVA_SyncPump: "if sending, send the next chunk"), so the list
// goes up at one 50-song message per frame: ~620 frames for 31k songs. FST
// replaces the pump with one that calls the game's own chunk sender several
// times per frame. Each call serializes its message straight into the network
// writer before returning, so the reused message object is safe, and the
// server gets the same messages in the same order, just sooner.
// By default the whole list is queued in one frame; the network library then
// sends it as fast as the server confirms it.
// FST_SEND_CHUNKS=<n> sets chunks per frame instead (1 = the game's pace); 0 = off.
static constexpr uintptr_t RVA_SyncPump = 0x2e5f50;       // void (SongSync*, MI*)
static constexpr uintptr_t RVA_SendHashChunk = 0x2e6180;  // void (SongSync*, MI*): sends the next <=50 hashes
static constexpr int kSendAll = 1000000;
static int g_sendChunks = kSendAll;
static ULONGLONG g_sendStartedAt = 0;
static int g_sendFrames = 0;
static ULONGLONG g_watchStartedAt = 0;   // start of the upload being watched for the server's answers
static ULONGLONG g_watchSentAt = 0;      // when its last chunk was handed to the network
static int32_t g_watchTotal = 0;
static Il2CppObject* g_syncReportObj = nullptr;

static void hk_SyncPump(Il2CppObject* sync, void*) {
    if (!at<uint8_t>(sync, kSyncSending)) return;
    auto send = (void (*)(Il2CppObject*, void*))(g_base + RVA_SendHashChunk);
    if (!g_sendStartedAt) { g_sendStartedAt = GetTickCount64(); g_sendFrames = 0; }
    g_sendFrames++;
    for (int i = 0; i < g_sendChunks; i++) {
        int32_t before = at<int32_t>(sync, kSyncHashesSent);
        send(sync, nullptr);
        if (!at<uint8_t>(sync, kSyncSending) || at<int32_t>(sync, kSyncHashesSent) == before) break;
    }
    if (!at<uint8_t>(sync, kSyncSending)) {
        logf("song list queued for the server: %d songs in %.2f s over %d frame%s",
             at<int32_t>(sync, kSyncHashesSent), (GetTickCount64() - g_sendStartedAt) / 1000.0, g_sendFrames, g_sendFrames == 1 ? "" : "s");
        g_watchStartedAt = g_sendStartedAt;
        g_watchSentAt = GetTickCount64();
        g_watchTotal = at<int32_t>(sync, kSyncHashesSent);
        g_syncReportObj = sync;
        g_sendStartedAt = 0;
    }
}

// After an upload, watch (once per frame) until the server has answered for
// every song, and log how long the whole exchange took from the first chunk.
static void sync_report_if_due() {
    if (!g_watchStartedAt) return;
    ULONGLONG now = GetTickCount64();
    Il2CppObject* sync = online_song_sync();
    if (!sync || sync != g_syncReportObj) { g_watchStartedAt = 0; return; }
    int32_t got = at<int32_t>(sync, kSyncSongsReceived);
    bool done = got >= g_watchTotal;
    if (!done && now - g_watchSentAt < 60000) return;
    void* cls = *(void**)(g_base + RVA_SongSyncTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    logf("server answered for %d of %d songs %.2f s after the first chunk (%.2f s after the last was sent)%s; %d available in this lobby",
         got, g_watchTotal, (now - g_watchStartedAt) / 1000.0, (now - g_watchSentAt) / 1000.0,
         done ? "" : " -- gave up waiting", statics ? at<int32_t>(statics, 0x10) : -1);
    g_watchStartedAt = 0;
}

// ---------------------------------------------------------------- rescan requests from other programs
// Truss (or anything else in the same Windows session) can ask for a rescan by
// setting the named event Local\FST.Rescan. A small thread waits on it and marks
// a request; the next main-menu, song-select or lobby frame picks it up like an
// F9 press (the game thread never waits on anything). The request doesn't need
// Clone Hero to be the focused window; every other F9 rule applies. If no menu
// frame picks it up within 0.6 s (the game is in a song, say), it's refused.
// FST.status (in FST's folder) says how the last rescan went, for that program
// to read: {"state": "idle|scanning|done|refused", "reason", "seconds", "at",
// "source": "f9|request", "version"}. Rewritten whole on each change.
static wchar_t g_statusPath[MAX_PATH];
static std::mutex g_statusMu;
static std::atomic<ULONGLONG> g_requestAt{0};   // a request waiting for a menu frame (tick count), 0 if none
static std::atomic<bool> g_lastSeenOnline{false};  // as of the last menu frame
static bool g_scanFromRequest;    // the running F9 scan was asked for through the event
static ULONGLONG g_scanStartedAt;  // an F9 scan is running (tick count), 0 if not
static bool g_scanSeenRunning;     // and the game's isScanning flag has been seen set for it

static void write_status(const char* state, const char* reason, double seconds, bool fromRequest) {
    if (!g_statusPath[0]) return;
    std::string r;
    for (const char* c = reason ? reason : ""; *c; c++) {
        if (*c == '"' || *c == '\\') r += '\\';
        if ((unsigned char)*c >= 0x20) r += *c;
    }
    SYSTEMTIME t; GetSystemTime(&t);
    char buf[512];
    int n = snprintf(buf, sizeof buf,
                     "{\"state\": \"%s\", \"reason\": \"%s\", \"seconds\": %.1f, \"at\": \"%04d-%02d-%02dT%02d:%02d:%02d.%03dZ\", "
                     "\"source\": \"%s\", \"version\": \"%s\"}\n",
                     state, r.c_str(), seconds, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                     fromRequest ? "request" : "f9", kVersion);
    if (n <= 0 || n >= (int)sizeof buf) return;
    std::lock_guard<std::mutex> lk(g_statusMu);
    wchar_t tmp[MAX_PATH + 8];
    swprintf_s(tmp, L"%s.tmp", g_statusPath);
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, buf, (DWORD)n, &wrote, nullptr);
    CloseHandle(h);
    if (ok && wrote == (DWORD)n) MoveFileExW(tmp, g_statusPath, MOVEFILE_REPLACE_EXISTING);
    else DeleteFileW(tmp);
}

// Logs "F9: <log>" and, for the status file, gives the reason in words for the person asking.
static void refuse(bool fromRequest, const char* log, const char* reason) {
    logf("F9%s: %s", fromRequest ? " (requested)" : "", log);
    write_status("refused", reason, 0, fromRequest);
}

static DWORD WINAPI request_thread(void* evt) {
    for (;;) {
        if (WaitForSingleObject((HANDLE)evt, INFINITE) != WAIT_OBJECT_0) return 0;
        ULONGLONG t = GetTickCount64();
        ULONGLONG none = 0;
        if (!g_requestAt.compare_exchange_strong(none, t)) continue;  // one already waiting
        logf("rescan requested");
        Sleep(600);
        ULONGLONG mine = t;
        if (g_requestAt.compare_exchange_strong(mine, 0)) {
            bool online = g_lastSeenOnline.load();
            refuse(true, online ? "ignored (not on a menu; online, F9 only works in the lobby)" : "ignored (not on a menu)",
                   online ? "Go to the lobby screen" : "Go to the main menu or song select");
        }
    }
}

// Where song select was when F9 was pressed there: the game's end-of-scan step
// (SongSelect 0x244ea0, via the scan coroutine) puts it back at the top, and the
// scan re-sorts by the "Default Sort Filter" setting (SongList 0x2cb580).
struct SongSelectPlace { bool valid = false, haveSong = false; int row = 0, sort = -1; uint8_t checksum[16] = {}; };
static SongSelectPlace g_place;
static void save_song_select_place(Il2CppObject* menu);

// With no song cache the game scans by itself on the title screen without showing it. F9 then
// brings up the scanning screen, in the way the game does it when Play is chosen during that scan
// (SongScan 0x120020). The scan keeps its texts up to date either way, and hides the screen when
// it ends.
static bool show_running_scan(Il2CppObject* ss) {
    Il2CppObject* container = at<Il2CppObject*>(ss, kSsContainer);
    if (online_client() || !on_screen(at<Il2CppObject*>(ss, kSsMainMenu))) return false;
    if (!unity_alive(container) || game_ActiveInHierarchy(container, nullptr)) return false;
    game_SetActive(container, true, nullptr);
    *(uint8_t*)((uint8_t*)ss + kSsWaitForFinish) = 1;
    logf("F9: a scan was already running; showing its screen");
    return true;
}

static void try_hotkey_scan(bool fromRequest) {
    Il2CppObject* ss = find_song_scan();
    if (!ss) { refuse(fromRequest, "song scanner not found here", "Clone Hero's song scanner isn't ready yet"); return; }
    if (at<uint8_t>(ss, kSsIsScanning)) {
        if (fromRequest || !show_running_scan(ss)) refuse(fromRequest, "already scanning", "A scan is already running");
        return;
    }
    bool online = online_client() != nullptr;
    if (online) {
        if (!g_onlineF9) { refuse(fromRequest, "online rescan is turned off (FST_ONLINE_F9=0)", "Online rescan is turned off (FST_ONLINE_F9=0)"); return; }
        Il2CppObject* sync = online_song_sync();
        if (sync && at<uint8_t>(sync, kSyncSending)) {
            refuse(fromRequest, "your song list is still being sent to the server; try again in a moment",
                   "Your song list is still being sent to the server; try again in a moment");
            return;
        }
        if (on_screen(at<Il2CppObject*>(ss, kSsSongSelect))) { refuse(fromRequest, "not in online song select, only in the lobby", "Go to the lobby screen"); return; }
    } else if (!on_screen(at<Il2CppObject*>(ss, kSsMainMenu)) && !on_screen(at<Il2CppObject*>(ss, kSsSongSelect))) {
        refuse(fromRequest, "only works on the main menu or song select", "Go to the main menu or song select");
        return;
    }
    Il2CppObject* container = at<Il2CppObject*>(ss, kSsContainer);
    if (!unity_alive(container)) { refuse(fromRequest, "scan screen missing", "Clone Hero's scanning screen isn't available here"); return; }
    if (online) {
        g_onlineResendDeadline = GetTickCount64() + 120000;
        const uint8_t* c = list_checksum();
        if (c) std::copy_n(c, sizeof g_checksumBefore, g_checksumBefore); else std::fill_n(g_checksumBefore, sizeof g_checksumBefore, 0);
        g_onlineScanPending = true;
    }
    Il2CppObject* routine = game_SongScanRoutine(ss, true, nullptr);
    Il2CppObject* co = game_StartCoroutine(ss, routine, nullptr);
    p_wbarrier(ss, (void**)((uint8_t*)ss + kSsCoroutine), co);
    game_SetActive(container, true, nullptr);
    *(uint8_t*)((uint8_t*)ss + kSsWaitForFinish) = 1;
    g_refreshPending = true;
    g_holdMenuMusic = !online && on_screen(at<Il2CppObject*>(ss, kSsSongSelect));
    if (g_holdMenuMusic) save_song_select_place(at<Il2CppObject*>(ss, kSsSongSelect));
    else g_place.valid = false;
    g_scanStartedAt = GetTickCount64();
    g_scanSeenRunning = at<uint8_t>(ss, kSsIsScanning) != 0;
    g_scanFromRequest = fromRequest;
    logf("F9%s: song scan started", fromRequest ? " (requested)" : "");
    write_status("scanning", "", 0, fromRequest);
}

// At the end of every scan the game tells the main menu's music player to play
// (MenuMusic, RVA 0x2ed6b0), because a scan normally runs from Settings on the
// main menu. After an F9 scan started in song select, that menu music would
// start behind song select and cut song previews short. So for that one call
// (the scan has finished, song select is still on screen) we skip it.
static constexpr uintptr_t RVA_MenuMusicPlay = 0xdce60;  // void (MenuMusic*, MI*)
static const uint8_t kMenuMusicPlayPrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x20};
using MenuMusicFn = void (*)(Il2CppObject*, void*);
static MenuMusicFn orig_MenuMusicPlay;

static void hk_MenuMusicPlay(Il2CppObject* self, void* mi) {
    if (g_holdMenuMusic) {
        Il2CppObject* ss = find_song_scan();
        if (ss && !at<uint8_t>(ss, kSsIsScanning)) {
            g_holdMenuMusic = false;
            if (on_screen(at<Il2CppObject*>(ss, kSsSongSelect))) { logf("F9: kept menu music off (still in song select)"); return; }
        }
    }
    orig_MenuMusicPlay(self, mi);
}

// For testing without a keyboard: FST_TEST_F9=<seconds> acts as one F9 press that long after start.
static ULONGLONG g_testF9At = [] {
    wchar_t v[16];
    return GetEnvironmentVariableW(L"FST_TEST_F9", v, 16) ? GetTickCount64() + 1000ull * _wtoi(v) : 0ull;
}();

// Every open menu runs BaseMenu.Update, including the pause menu during a song.
// A press is only acted on from MainMenu's or SongSelect's own Update; if
// neither picks it up within a quarter of a second, it's dropped.
static ULONGLONG g_f9PendingAt;
static void* g_mainMenuClass;
static void* g_songSelectClass;

static bool is_scan_menu(Il2CppObject* self) {
    void* k = self ? self->klass : nullptr;
    if (!k) return false;
    const char* n = il2cpp.class_get_name ? il2cpp.class_get_name(k) : nullptr;
    if (!n) return false;
    if (online_client()) {
        // Online: only the lobby screen, never song select, menus or the pause menu.
        return g_onlineF9 && !strcmp(n, "PlayerProfileMenu");
    }
    if (k == g_mainMenuClass || k == g_songSelectClass) return true;
    if (!strcmp(n, "MainMenu")) { g_mainMenuClass = k; return true; }
    if (!strcmp(n, "SongSelect")) { g_songSelectClass = k; return true; }
    return false;
}

// After an F9 scan the game's end-of-scan refresh doesn't rebuild what song
// select shows; re-entering song select does, in its OnEnable (RVA 0x2426a0):
//   if (!SongList.IsCurrent("Available")) {
//       entry  = SongList.At(menu.SelectedIndex());
//       SongList.Apply(Filter("Available", entry), "Available", false);
//       menu.RefreshView();                                     // vtable 0x2d8 (slot 26)
//       menu.Select(entry is SongEntry ? SongList.IndexOf(entry) : 0, true);  // vtable 0x218 (slot 14)
//   }
// We run exactly that block on the open song select, from the end of its
// Update. (Closing and reopening the menu instead cut song previews short:
// it kills the preview coroutine part way through.)
static constexpr uintptr_t RVA_SongListIsCurrent = 0x22c7f0;   // bool (string, MI*)
static constexpr uintptr_t RVA_MenuSelectedIndex = 0xa33e0;   // int (BaseMenu*, MI*)
static constexpr uintptr_t RVA_SongListAt = 0x224b90;          // object (int, MI*)
static constexpr uintptr_t RVA_SongListFilter = 0x1b6320;       // object (string, object, MI*)
static constexpr uintptr_t RVA_SongListApply = 0x2298d0;       // void (object filter, string, bool, MI*)
static constexpr uintptr_t RVA_SongListIndexOf = 0x227cc0;     // int (SongEntry*, MI*)
static constexpr uintptr_t RVA_StrAvailableSlot = 0x3cc4c88;   // string literal "Available" (set once OnEnable has run)
static constexpr uintptr_t RVA_SongEntryTypeInfo = 0x3ce0ba0;

static constexpr size_t kMenuScroll = 0x3c;     // BaseMenu: first visible item
static constexpr size_t kMenuRow = 0x40;        // BaseMenu: selected row on screen
static constexpr size_t kMenuMaxScroll = 0x44;  // BaseMenu: largest first-visible item

static bool is_instance_of(Il2CppObject* o, void* cls) {  // same check the game's code does
    if (!o || !cls) return false;
    uint8_t want = *((uint8_t*)cls + 0x130), have = *((uint8_t*)o->klass + 0x130);
    if (have < want || want == 0) return false;
    void** hier = *(void***)((uint8_t*)o->klass + 0xc8);
    return hier && hier[want - 1] == cls;
}

// Earlier in the same OnEnable (0x242819-0x242a3d), offline, song select sets
// its song count label:
//   label.text = Localizer.Instance.Get("Songs") + ": ";
//   label.text = label.text + string.Format("{0}", SongList.Count);
// The online branch ("{0}/{1}" with the server's count) isn't needed: FST never
// refreshes song select while online.
static constexpr uintptr_t RVA_LocalizerInstance = 0x1677b0;   // object (MI*)
static constexpr uintptr_t RVA_LocalizerGet = 0x167660;        // string (object, string, MI*)
static constexpr uintptr_t RVA_StringConcat2 = 0x1981fb0;      // string (s0, s1, MI*)
static constexpr uintptr_t RVA_StringFormat1 = 0x1985410;      // string (fmt, object, MI*)
static constexpr uintptr_t RVA_SongListCount = 0x228fc0;       // int (MI*)
static constexpr uintptr_t RVA_NetManagerIsOnline = 0x233470;  // bool (CHNetManager*, MI*), as OnEnable checks it
static constexpr uintptr_t RVA_IntTypeInfo = 0x3c9fa08;
static constexpr uintptr_t RVA_StrSongsSlot = 0x3cf5a58;       // "Songs"
static constexpr uintptr_t RVA_StrColonSpaceSlot = 0x3d14690;  // ": "
static constexpr uintptr_t RVA_StrFormat0Slot = 0x3d19dc0;     // "{0}"
static constexpr size_t kSongSelectCountLabel = 0x1e8;

static bool literal_is(uintptr_t slot, std::u16string_view want) {
    auto s = *(Il2CppString**)(g_base + slot);
    return s && std::u16string_view(s->chars, (size_t)s->length) == want;
}

static bool refresh_song_count_label(Il2CppObject* menu) {
    static auto value_box = (Il2CppObject * (*)(void*, void*))GetProcAddress(GetModuleHandleW(L"GameAssembly.dll"), "il2cpp_value_box");
    void* intClass = *(void**)(g_base + RVA_IntTypeInfo);
    if (!value_box || !intClass || !literal_is(RVA_StrSongsSlot, u"Songs") ||
        !literal_is(RVA_StrColonSpaceSlot, u": ") || !literal_is(RVA_StrFormat0Slot, u"{0}"))
        return false;
    void* netCls = *(void**)(g_base + RVA_NetManagerTypeInfo);
    void* netStatics = netCls ? at<void*>(netCls, 0xb8) : nullptr;
    Il2CppObject* net = netStatics ? at<Il2CppObject*>(netStatics, 0) : nullptr;
    if (!net || ((bool (*)(Il2CppObject*, void*))(g_base + RVA_NetManagerIsOnline))(net, nullptr)) return false;
    Il2CppObject* label = at<Il2CppObject*>(menu, kSongSelectCountLabel);
    Il2CppObject* loc = ((Il2CppObject * (*)(void*))(g_base + RVA_LocalizerInstance))(nullptr);
    if (!label || !loc) return false;
    auto concat = (Il2CppString * (*)(Il2CppString*, Il2CppString*, void*))(g_base + RVA_StringConcat2);
    uint8_t* lk = (uint8_t*)label->klass;
    auto set_text = *(void (**)(Il2CppObject*, Il2CppString*, void*))(lk + 0x558);
    auto get_text = *(Il2CppString * (**)(Il2CppObject*, void*))(lk + 0x548);
    Il2CppString* songs = ((Il2CppString * (*)(Il2CppObject*, Il2CppString*, void*))(g_base + RVA_LocalizerGet))(
        loc, *(Il2CppString**)(g_base + RVA_StrSongsSlot), nullptr);
    set_text(label, concat(songs, *(Il2CppString**)(g_base + RVA_StrColonSpaceSlot), nullptr), *(void**)(lk + 0x560));
    Il2CppString* cur = get_text(label, *(void**)(lk + 0x550));
    int32_t n = ((int32_t (*)(void*))(g_base + RVA_SongListCount))(nullptr);
    Il2CppObject* boxed = value_box(intClass, &n);
    Il2CppString* num = ((Il2CppString * (*)(Il2CppString*, Il2CppObject*, void*))(g_base + RVA_StringFormat1))(
        *(Il2CppString**)(g_base + RVA_StrFormat0Slot), boxed, nullptr);
    set_text(label, concat(cur, num, nullptr), *(void**)(lk + 0x560));
    logf("F9: song count updated (%d)", n);
    return true;
}

static constexpr uintptr_t RVA_SongListSort = 0x225710;        // void (sorter, MI*); stores its index at statics+0x50
static constexpr uintptr_t RVA_SongListTypeInfo = 0x3cabc38;
static constexpr uintptr_t RVA_SongListTryGet = 0x22a1d0;       // bool (Checksum*, SongEntry** out, MI*)
static constexpr size_t kSlCurrentSort = 0x50, kSlSorters = 0x68;  // SongList statics
static constexpr size_t kSongEntryChecksum = 0x38;

static uint8_t* song_list_statics() {
    void* cls = *(void**)(g_base + RVA_SongListTypeInfo);
    return cls && at<int32_t>(cls, 0xe0) ? at<uint8_t*>(cls, 0xb8) : nullptr;
}

static void save_song_select_place(Il2CppObject* menu) {
    g_place = {};
    uint8_t* st = song_list_statics();
    if (!menu || !st) return;
    g_place.row = at<int32_t>(menu, kMenuRow);
    g_place.sort = at<int32_t>(st, kSlCurrentSort);
    int idx = ((int (*)(Il2CppObject*, void*))(g_base + RVA_MenuSelectedIndex))(menu, nullptr);
    Il2CppObject* entry = ((Il2CppObject * (*)(int, void*))(g_base + RVA_SongListAt))(idx, nullptr);
    if (is_instance_of(entry, *(void**)(g_base + RVA_SongEntryTypeInfo))) {
        std::copy_n((const uint8_t*)entry + kSongEntryChecksum, 16, g_place.checksum);
        g_place.haveSong = true;
    }
    g_place.valid = true;
}

// The song with the saved checksum in the rescanned library, if it's still there.
static Il2CppObject* saved_song() {
    if (!g_place.haveSong || !song_list_statics()) return nullptr;
    Il2CppObject* e = nullptr;
    auto tryGet = (bool (*)(const void*, Il2CppObject**, void*))(g_base + RVA_SongListTryGet);
    return tryGet(g_place.checksum, &e, nullptr) ? e : nullptr;
}

static void restore_sort() {
    uint8_t* st = song_list_statics();
    if (!g_place.valid || g_place.sort < 0 || !st || at<int32_t>(st, kSlCurrentSort) == g_place.sort) return;
    Il2CppObject* sorters = at<Il2CppObject*>(st, kSlSorters);
    if (!sorters || g_place.sort >= at<int32_t>(sorters, 0x18)) return;
    Il2CppObject* sorter = at<Il2CppObject*>(sorters, 0x20 + 8 * (size_t)g_place.sort);
    ((void (*)(Il2CppObject*, void*))(g_base + RVA_SongListSort))(sorter, nullptr);
    logf("F9: sort put back to the one in use before the scan");
}

static bool rebuild_song_select(Il2CppObject* menu) {
    auto avail = *(Il2CppString**)(g_base + RVA_StrAvailableSlot);
    if (!avail || std::u16string_view(avail->chars, (size_t)avail->length) != u"Available") return false;
    if (!refresh_song_count_label(menu)) logf("F9: couldn't update the song count; it updates next time song select opens");
    restore_sort();
    Il2CppObject* saved = saved_song();
    uint8_t* k = (uint8_t*)menu->klass;
    Il2CppObject* entry = saved;
    if (!((bool (*)(Il2CppString*, void*))(g_base + RVA_SongListIsCurrent))(avail, nullptr)) {
        if (!entry) {
            int idx = ((int (*)(Il2CppObject*, void*))(g_base + RVA_MenuSelectedIndex))(menu, nullptr);
            entry = ((Il2CppObject * (*)(int, void*))(g_base + RVA_SongListAt))(idx, nullptr);
        }
        Il2CppObject* filter = ((Il2CppObject * (*)(Il2CppString*, Il2CppObject*, void*))(g_base + RVA_SongListFilter))(avail, entry, nullptr);
        ((void (*)(Il2CppObject*, Il2CppString*, bool, void*))(g_base + RVA_SongListApply))(filter, avail, false, nullptr);
    }
    (*(void (**)(Il2CppObject*, void*))(k + 0x2d8))(menu, *(void**)(k + 0x2e0));
    int oldRow = g_place.valid ? g_place.row : -1;
    g_place.valid = false;
    int sel = 0;
    bool isSong = is_instance_of(entry, *(void**)(g_base + RVA_SongEntryTypeInfo));
    if (isSong) sel = ((int (*)(Il2CppObject*, void*))(g_base + RVA_SongListIndexOf))(entry, nullptr);
    if (!isSong || sel < 0 || oldRow < 0) {
        logf("F9: selected song not found after the scan; selection starts from the top");
        (*(void (**)(Il2CppObject*, int, bool, void*))(k + 0x218))(menu, sel, true, *(void**)(k + 0x220));
        return true;
    }
    // Select (BaseMenu slot 14, 0xa2a80) puts the selection on row startScrollingTop.
    // After an F9 scan, keep it on the row it was on instead: same scroll arithmetic,
    // first visible item = sel - row, clamped to 0..max scroll (+0x44).
    (*(void (**)(Il2CppObject*, int, bool, void*))(k + 0x218))(menu, sel, false, *(void**)(k + 0x220));
    int maxScroll = at<int32_t>(menu, kMenuMaxScroll);
    int scroll = std::clamp(sel - oldRow, 0, std::max(maxScroll, 0));
    if (sel - scroll >= 0) {
        *(int32_t*)((uint8_t*)menu + kMenuScroll) = scroll;
        *(int32_t*)((uint8_t*)menu + kMenuRow) = sel - scroll;
    }
    (*(void (**)(Il2CppObject*, void*))(k + 0x1a8))(menu, *(void**)(k + 0x1b0));  // what Select(…, true) runs
    return true;
}

static void refresh_song_select_if_done(Il2CppObject* self) {
    Il2CppObject* ss = find_song_scan();
    if (!ss || at<uint8_t>(ss, kSsIsScanning)) return;  // still scanning
    Il2CppObject* songSelect = at<Il2CppObject*>(ss, kSsSongSelect);
    if (g_onlineF9 && online_client()) { g_refreshPending = false; return; }  // online: leave song select alone
    if (!on_screen(songSelect)) { g_refreshPending = false; return; }  // it rebuilds when opened anyway
    if (self != songSelect) return;                                     // wait for song select's own Update
    g_refreshPending = false;
    if (rebuild_song_select(songSelect)) logf("F9: song list refreshed");
    else logf("F9: couldn't refresh the song list here; it updates next time song select opens");
}
