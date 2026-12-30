// fst_plays.h: part of fst.cpp, split out only to keep files small. It is included by
// fst.cpp at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: the history of plays (FST.plays).

// ---------------------------------------------------------------- history of plays
// After every song the game writes its results (score, notes hit in each section and so on) to
// scorestats.json, over the last ones. A thread of FST's own looks at that file's size and time
// once a second and copies each new one to the end of FST.plays, in FST's folder, one play to a
// line, so Truss (or anything else) can read the plays it wasn't open for.
// The game's file is only read, and only once it has stopped changing.
// Those results only count misses by section, so FST adds which notes they were: the game marks
// every note hit or missed, and when it takes a player down after a song, FST copies the missed
// ones' places in the chart (see "missed notes" below), and where Star Power was used (see
// "Star Power"). Those two parts hook the game; on a build it doesn't know, plays are kept without.
// play_history=0 in FST.ini turns the history off: nothing is read or written then, though a song's
// missed notes are still noted in memory, so it can be switched on in the middle of a song.
// FST_PLAYS=0 leaves out all of this, the hooks too.
static wchar_t g_playsPath[MAX_PATH];
static constexpr size_t kResultsMax = 4 << 20;     // a results file is a few KB
static constexpr size_t kPlaysMax = 8 << 20;       // over this when the game starts, the oldest half goes

// ---- missed notes
// void BasePlayer.OnDestroy(): Unity calls it once for each player when the song's scene goes
// away, before the results are shown.
static constexpr uintptr_t RVA_PlayerOnDestroy = 0x2e8290;
static const uint8_t kPlayerOnDestroyPrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x20};  // push rbx; sub rsp, 0x20
static constexpr size_t kBpNotes = 0x140;                                                // BasePlayer: List<Note>, cleared in OnDestroy
static constexpr size_t kNoteTick = 0x40, kNoteKind = 0x7c, kNoteState = 0x84;           // Note
static constexpr uint32_t kNoteChild = 4;                                                // a chord's further notes
static constexpr uint16_t kNoteHit = 1, kNoteMissed = 2;
static constexpr uintptr_t kNotesMax = 200000;
// Set as a note is hit: Star Power counted for it only because it was hit early or late, or was lost
// that close to its end.
static constexpr uint16_t kNoteSqueezedIn = 0x10, kNoteSqueezedOut = 0x20;
static const char kMissedKey[] = ",\"fst_missed\":";

// ---- Star Power
// Single player only: online, and with more than one player, nothing is noted. The hit engine's
// "Star Power on" and "Star Power off" run while a song is played, a few times each; after the
// game's own code, FST reads the engine's place in the chart. It never writes to the engine.
static constexpr uintptr_t RVA_SpOn = 0x2130ab0, RVA_SpOff = 0x21308d0;
static const uint8_t kSpPrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x20};  // push rbx; sub rsp, 0x20 (both)
static constexpr size_t kBpEngine = 0x120;                                   // BasePlayer: its engine
static constexpr size_t kEngineSpActive = 0x42, kEngineTick = 0x108, kEngineSpCount = 0xb4;
static constexpr size_t kSpMax = 256;
struct SpLog { void* engine; uint32_t count; int64_t tick[kSpMax][2]; };  // {on, off}; off -1: still on
static std::mutex g_spLock;
static SpLog g_sp;  // of the last engine that used it
static MenuUpdateFn orig_SpOn, orig_SpOff;

static void note_sp_on(Il2CppObject* engine) noexcept {
    if (online_client()) return;
    std::lock_guard<std::mutex> lk(g_spLock);
    // Another player's, or this one's first: a new run.
    if (g_sp.engine != engine || at<int32_t>(engine, kEngineSpCount) == 1) g_sp.engine = engine, g_sp.count = 0;
    if (g_sp.count >= kSpMax) return;
    g_sp.tick[g_sp.count][0] = at<int64_t>(engine, kEngineTick);
    g_sp.tick[g_sp.count++][1] = -1;
}

static void note_sp_off(Il2CppObject* engine) noexcept {
    std::lock_guard<std::mutex> lk(g_spLock);
    if (g_sp.engine == engine && g_sp.count && g_sp.tick[g_sp.count - 1][1] < 0) g_sp.tick[g_sp.count - 1][1] = at<int64_t>(engine, kEngineTick);
}

static void hk_SpOn(Il2CppObject* engine, void* mi) {
    orig_SpOn(engine, mi);
    note_sp_on(engine);
}

static void hk_SpOff(Il2CppObject* engine, void* mi) {
    bool was = at<uint8_t>(engine, kEngineSpActive) != 0;
    orig_SpOff(engine, mi);
    if (was) note_sp_off(engine);
}

// The player's activations, then forgotten; false when they aren't all known. One still on when
// the song ends is played out by the game first, so its end can be past the last note.
static bool take_sp(Il2CppObject* player, std::vector<std::pair<int64_t, int64_t>>& out) {
    Il2CppObject* engine = at<Il2CppObject*>(player, kBpEngine);
    std::lock_guard<std::mutex> lk(g_spLock);
    bool own = engine && g_sp.engine == engine;
    if (own)
        for (uint32_t i = 0; i < g_sp.count; i++) out.emplace_back(g_sp.tick[i][0], g_sp.tick[i][1] < 0 ? at<int64_t>(engine, kEngineTick) : g_sp.tick[i][1]);
    g_sp.engine = nullptr, g_sp.count = 0;
    return engine && orig_SpOn && !online_client() && at<int32_t>(engine, kEngineSpCount) == (int32_t)out.size();
}

static void install_sp(uint8_t*& nearMem) {
    uint8_t* on = (uint8_t*)(g_base + RVA_SpOn);
    uint8_t* off = (uint8_t*)(g_base + RVA_SpOff);
    if (memcmp(on, kSpPrologue, sizeof kSpPrologue) != 0 || memcmp(off, kSpPrologue, sizeof kSpPrologue) != 0) {
        logf("play history: Star Power code is not what FST expects; plays are kept without their activations");
        return;
    }
    orig_SpOff = (MenuUpdateFn)hook_prologue(nearMem, off, sizeof kSpPrologue, (void*)hk_SpOff);
    orig_SpOn = (MenuUpdateFn)hook_prologue(nearMem, on, sizeof kSpPrologue, (void*)hk_SpOn);
    logf("play history: Star Power activations ready");
}

// One player's song: how many notes were hit, out of how many, and the ticks of the missed ones.
struct Missed { uint32_t notes = 0, hit = 0; std::vector<int64_t> ticks; std::vector<int64_t> squeezedIn, squeezedOut; std::vector<std::pair<int64_t, int64_t>> sp; bool spKnown = false; };
static std::mutex g_missedLock;
static std::vector<Missed> g_missed;  // the players of the last song
static ULONGLONG g_missedAt;
static MenuUpdateFn orig_PlayerOnDestroy;

// The ticks of some of the notes: how many there are, and the ones there was room for.
struct Picked { uint16_t state; int64_t* ticks; uint32_t room, count; };

// Counts the notes, and copies the ticks of those in each state asked for. False: not as expected.
static bool read_notes(Il2CppObject* player, uint32_t& notes, uint32_t& hit, Picked (&picked)[3]) {
    notes = hit = 0;
    for (Picked& p : picked) p.count = 0;
    __try {
        Il2CppObject* list = at<Il2CppObject*>(player, kBpNotes);
        Il2CppArray* all = list ? at<Il2CppArray*>(list, 0x10) : nullptr;
        int32_t size = list ? at<int32_t>(list, 0x18) : 0;
        if (!all || size < 0 || (uintptr_t)size > all->max_length || (uintptr_t)size > kNotesMax) return false;
        auto** note = (Il2CppObject**)((uint8_t*)all + kArrayData);
        for (int32_t i = 0; i < size; i++) {
            if (!note[i] || (at<uint32_t>(note[i], kNoteKind) & kNoteChild)) continue;
            notes++;
            uint16_t state = at<uint16_t>(note[i], kNoteState);
            if (state & kNoteHit) hit++, state &= ~kNoteMissed;
            for (Picked& p : picked) {
                if (!(state & p.state)) continue;
                if (p.count < p.room) p.ticks[p.count] = at<int64_t>(note[i], kNoteTick);
                p.count++;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Only reads the game's notes, into FST's own memory: nothing of the game's is written, so what
// it does with the score can't differ. Whatever goes wrong in here ends in here.
static void keep_missed(Il2CppObject* player) noexcept {
    try {
        Missed m;
        m.spKnown = take_sp(player, m.sp);  // first, so none are left over for a later song
        std::vector<int64_t>* into[3] = {&m.ticks, &m.squeezedIn, &m.squeezedOut};
        Picked picked[3] = {{kNoteMissed}, {kNoteSqueezedIn}, {kNoteSqueezedOut}};
        if (!read_notes(player, m.notes, m.hit, picked) || !m.notes) return;
        for (int i = 0; i < 3; i++) {
            into[i]->resize(picked[i].count);
            picked[i].ticks = into[i]->data(), picked[i].room = picked[i].count;
        }
        if (!read_notes(player, m.notes, m.hit, picked)) return;
        for (const Picked& p : picked)
            if (p.count != p.room) return;
        std::lock_guard<std::mutex> lk(g_missedLock);
        // A song's players go together; older ones are from a song that was left early.
        ULONGLONG now = GetTickCount64();
        if (now - g_missedAt > 1000) g_missed.clear();
        g_missedAt = now;
        g_missed.push_back(std::move(m));
    } catch (...) {
    }
}

static void hk_PlayerOnDestroy(Il2CppObject* self, void* mi) {
    keep_missed(self);
    orig_PlayerOnDestroy(self, mi);
}

static void install_missed(uint8_t*& nearMem) {
    if (g_playHistory.env_off()) return;
    uint8_t* fn = (uint8_t*)(g_base + RVA_PlayerOnDestroy);
    if (memcmp(fn, kPlayerOnDestroyPrologue, sizeof kPlayerOnDestroyPrologue) != 0) {
        logf("play history: player code is not what FST expects; plays are kept without their missed notes");
        return;
    }
    orig_PlayerOnDestroy = (MenuUpdateFn)hook_prologue(nearMem, fn, sizeof kPlayerOnDestroyPrologue, (void*)hk_PlayerOnDestroy);
    logf("play history: missed notes ready");
    install_sp(nearMem);
}

static void add_ticks(std::string& line, const std::vector<int64_t>& ticks) {
    for (size_t i = 0; i < ticks.size(); i++) {
        if (i) line += ',';
        line += std::to_string(ticks[i]);
    }
    line += ']';
}

// The play with its missed notes added at the end, one entry for each player:
//   ,"fst_missed":[{"notes":820,"hit":818,"ticks":[1920,2112],"sp":[[30720,36864]],
//     "squeezed_in":[36960],"squeezed_out":[]}]}
// Single player only: "sp" is where Star Power was switched on and off, in chart ticks, and the
// squeezed ones are the notes the game marked so (see kNoteSqueezedIn).
// Whoever reads them matches an entry to a player by its two counts.
static std::string with_missed(std::string line) {
    std::lock_guard<std::mutex> lk(g_missedLock);
    if (g_missed.empty() || line.empty() || line.back() != '}') return line;
    line.pop_back();
    line += kMissedKey;
    char sep = '[';
    for (const Missed& m : g_missed) {
        line += sep;
        line += "{\"notes\":" + std::to_string(m.notes) + ",\"hit\":" + std::to_string(m.hit) + ",\"ticks\":[";
        add_ticks(line, m.ticks);
        if (m.spKnown && g_missed.size() == 1) {
            line += ",\"sp\":[";
            for (size_t i = 0; i < m.sp.size(); i++) {
                if (i) line += ',';
                line += '[' + std::to_string(m.sp[i].first) + ',' + std::to_string(m.sp[i].second) + ']';
            }
            line += "],\"squeezed_in\":[";
            add_ticks(line, m.squeezedIn);
            line += ",\"squeezed_out\":[";
            add_ticks(line, m.squeezedOut);
        }
        line += '}';
        sep = ',';
    }
    line += "]}";
    return line;
}

// A line as the game wrote it, without what FST added.
static std::string without_missed(std::string line) {
    size_t at = line.rfind(kMissedKey);
    if (at != std::string::npos) line.replace(at, std::string::npos, "}");
    return line;
}

static bool read_whole(const wchar_t* path, size_t most, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && (unsigned long long)size.QuadPart <= most;
    if (ok) {
        out.resize((size_t)size.QuadPart);
        DWORD got = 0;
        ok = ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    }
    CloseHandle(h);
    return ok;
}

static bool write_whole(const wchar_t* path, DWORD access, DWORD create, std::string_view bytes) {
    HANDLE h = CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, create, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(h, bytes.data(), (DWORD)bytes.size(), &put, nullptr) && put == bytes.size();
    CloseHandle(h);
    return ok;
}

// The results as one line: JSON without the spaces and line breaks between its values. Empty
// when it isn't one whole object (half written, say) or isn't a play's results.
static std::string one_line(std::string_view json) {
    if (json.substr(0, 3) == "\xEF\xBB\xBF") json.remove_prefix(3);
    std::string out;
    out.reserve(json.size());
    int depth = 0;
    bool text = false, escaped = false, ended = false;
    for (char c : json) {
        if (text) {
            if ((unsigned char)c < 0x20) return {};  // never allowed inside JSON text
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') text = false;
        } else {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
            if (ended || (out.empty() && c != '{')) return {};
            if (c == '"') text = true;
            else if (c == '{' || c == '[') depth++;
            else if ((c == '}' || c == ']') && --depth == 0) ended = true;
        }
        out += c;
    }
    if (!ended || out.find("\"score_timestamp\"") == std::string::npos) return {};
    return out;
}

// Plays an older FST kept next to the dll after this one had started a history in its own folder
// (someone went back a version for a while) are added to the end of that history.
static void take_in_old_plays() {
    std::wstring old(g_iniPath);
    old.resize(old.rfind(L'\\') + 1);
    old += L"FST.plays";
    if (old == g_playsPath) return;
    // Renamed first, so they can't be added twice if the old file can't be deleted.
    std::wstring part = std::wstring(g_playsPath) + L".old";
    MoveFileExW(old.c_str(), part.c_str(), 0);
    std::string more, all;
    if (!read_whole(part.c_str(), kPlaysMax * 8, more)) return;
    if (!more.empty() && more.back() != '\n') more += '\n';
    if (read_whole(g_playsPath, kPlaysMax * 8, all) && !all.empty() && all.back() != '\n') more.insert(0, "\n");
    if (!write_whole(g_playsPath, FILE_APPEND_DATA, OPEN_ALWAYS, more)) return;
    DeleteFileW(part.c_str());
    logf("play history: added the plays an older FST kept next to the dll");
}

// The last play in the history, which is made ready to add to: not too long, and ending on a
// line of its own (Windows may have stopped in the middle of one).
static std::string open_plays() {
    std::string all;
    // Far past the limit it isn't FST's file any more; leave it be.
    if (!read_whole(g_playsPath, kPlaysMax * 8, all) || all.empty()) return {};
    if (all.back() != '\n') {
        write_whole(g_playsPath, FILE_APPEND_DATA, OPEN_ALWAYS, "\n");
        all += '\n';
    }
    if (all.size() > kPlaysMax) {
        size_t from = all.find('\n', all.size() - kPlaysMax / 2) + 1;
        std::wstring tmp = std::wstring(g_playsPath) + L".new";
        if (write_whole(tmp.c_str(), GENERIC_WRITE, CREATE_ALWAYS, std::string_view(all).substr(from)) &&
            MoveFileExW(tmp.c_str(), g_playsPath, MOVEFILE_REPLACE_EXISTING)) {
            logf("play history: dropped the oldest half (FST.plays was over %zu MB)", kPlaysMax >> 20);
        } else {
            DeleteFileW(tmp.c_str());
        }
    }
    size_t end = all.size() - 1, start = all.rfind('\n', end ? end - 1 : 0);
    start = start == std::string::npos || start >= end ? 0 : start + 1;
    return all.substr(start, end - start);
}

// Where the game keeps its results: PlayerData next to the game when it's there, else the
// game's folder in Documents.
static std::wstring results_path() {
    std::wstring dir(g_iniPath);  // next to the dll
    dir.resize(dir.rfind(L'\\') + 1);
    auto folder = [](const std::wstring& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); };
    if (folder(dir + L"PlayerData")) return dir + L"PlayerData\\scorestats.json";
    wchar_t docs[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docs))) return {};
    std::wstring ch = std::wstring(docs) + L"\\Clone Hero\\";
    return folder(ch + L"PlayerData") ? ch + L"PlayerData\\scorestats.json" : ch + L"scorestats.json";
}

static DWORD WINAPI plays_thread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    bool open = false;
    std::string last;
    WIN32_FILE_ATTRIBUTE_DATA before = {}, done = {};
    auto same = [](const WIN32_FILE_ATTRIBUTE_DATA& a, const WIN32_FILE_ATTRIBUTE_DATA& b) {
        return CompareFileTime(&a.ftLastWriteTime, &b.ftLastWriteTime) == 0 && a.nFileSizeLow == b.nFileSizeLow && a.nFileSizeHigh == b.nFileSizeHigh;
    };
    std::wstring results;
    bool warned = false;
    for (unsigned n = 0;; n++) {
        if (n % 60 == 0) results = results_path();  // the game makes its folders the first time it runs
        WIN32_FILE_ATTRIBUTE_DATA now = {};
        if (!g_playHistory) {  // what is played now isn't kept later either
            if (!results.empty() && GetFileAttributesExW(results.c_str(), GetFileExInfoStandard, &now)) done = before = now;
            {
                std::lock_guard<std::mutex> lk(g_missedLock);
                g_missed.clear();
            }
            Sleep(1000);
            continue;
        }
        if (!open) {
            open = true;
            take_in_old_plays();
            last = without_missed(open_plays());
            logf("play history ready (FST.plays)");
        }
        if (!results.empty() && GetFileAttributesExW(results.c_str(), GetFileExInfoStandard, &now) && !same(now, done)) {
            std::string json, line;
            // The same as a second ago: the game has finished writing it.
            if (same(now, before) && read_whole(results.c_str(), kResultsMax, json) && !(line = one_line(json)).empty()) {
                // (The first one read may be the last play of the time before.)
                bool kept = line == last;
                if (!kept) {
                    std::string full = with_missed(line);
                    kept = write_whole(g_playsPath, FILE_APPEND_DATA, OPEN_ALWAYS, full + '\n');
                    if (kept) logf("play kept in FST.plays%s", full.size() > line.size() ? ", with its missed notes" : "");
                }
                if (kept) {
                    last = std::move(line);
                    std::lock_guard<std::mutex> lk(g_missedLock);
                    g_missed.clear();
                    done = now;
                } else if (!warned) {
                    warned = true;
                    logf("couldn't write FST.plays (error %lu)", GetLastError());
                }
            }
            before = now;
        }
        Sleep(1000);
    }
}

static void start_plays() {
    if (g_playHistory.env_off()) { logf("play history: off (FST_PLAYS=0)"); return; }
    if (!g_playHistory) logf("play history: off");
    if (HANDLE t = CreateThread(nullptr, 0, plays_thread, nullptr, 0, nullptr)) CloseHandle(t);
}
