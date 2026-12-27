// Escape pauses a song, as Start does. escape_pause=0 under [options] in FST.ini turns it off, and
// then nothing here is hooked.
//
// BasePlayer.Update is where the game does it: if the song isn't paused and a local player pressed Start,
// it calls GameManager's pause function for that player. FST makes the same call from GameManager.Update.
#pragma once

static constexpr uintptr_t RVA_GameUpdate = 0x240a20;       // void (GameManager*, MI*)
static constexpr uint8_t kGameUpdatePrologue[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x60};  // push rdi / sub rsp, 0x60
static constexpr uintptr_t RVA_GamePause = 0x239820;        // void (GameManager*, player*, MI*)
static constexpr uintptr_t RVA_KeyPressed = 0x28dbbf0;      // bool (KeyCode, MI*): went down this frame
static constexpr int kKeyEscape = 27;
static constexpr size_t kGmPaused = 0x90, kGmSongOver = 0x91, kGmReady = 0x158;
static MenuUpdateFn orig_GameUpdate;

static bool escape_pressed() { return ((bool (*)(int, void*))(g_base + RVA_KeyPressed))(kKeyEscape, nullptr); }

// The first player at this PC (the others in an online song have no controller here)
static Il2CppObject* first_local_player() {
    void* cls = *(void**)(g_base + RVA_GlobalVariablesTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    void* gv = statics ? at<void*>(statics, 0x8) : nullptr;
    void* players = gv ? at<void*>(gv, kGvPlayers) : nullptr;
    for (int i = 0; i < array_size(players); i++) {
        Il2CppObject* p = array_item(players, i);
        void* profile = p ? at<void*>(p, kPlayerProfile) : nullptr;
        if (profile && at<void*>(p, kPlayerRewired) && !at<uint8_t>(profile, kProfileIsRemote)) return p;
    }
    return nullptr;
}

static void hk_GameUpdate(Il2CppObject* gm, void* mi) {
    static Il2CppObject* seen;
    static bool wasPaused;
    orig_GameUpdate(gm, mi);
    const bool paused = at<uint8_t>(gm, kGmPaused) != 0;
    // If Escape is also one of the player's own buttons, the menu may have just closed with this very press
    const bool playing = seen == gm && !wasPaused && !paused;
    seen = gm;
    wasPaused = paused;
    if (!escape_pressed() || !playing || !at<uint8_t>(gm, kGmReady) || at<uint8_t>(gm, kGmSongOver) || screen_is_fading()) return;
    Il2CppObject* player = first_local_player();
    if (!player) return;
    logf("escape: pausing the song");
    ((void (*)(Il2CppObject*, Il2CppObject*, void*))(g_base + RVA_GamePause))(gm, player, nullptr);
    wasPaused = at<uint8_t>(gm, kGmPaused) != 0;
}

static void hook_escape(uint8_t*& nearMem) {
    if (!option_on(L"escape_pause", nullptr)) { logf("escape: off"); return; }
    uint8_t* fn = (uint8_t*)(g_base + RVA_GameUpdate);
    if (memcmp(fn, kGameUpdatePrologue, sizeof kGameUpdatePrologue) != 0) { logf("escape: the game's code is different; left alone"); return; }
    orig_GameUpdate = (MenuUpdateFn)hook_prologue(nearMem, fn, sizeof kGameUpdatePrologue, (void*)hk_GameUpdate);
    logf("escape pauses songs");
}
