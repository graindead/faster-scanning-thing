// fst_plays.h: part of fst.cpp, split out only to keep files small. It is included by
// fst.cpp at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: the history of plays (FST.plays).

// ---------------------------------------------------------------- history of plays
// After every song the game writes its results (score, notes hit in each section and so on) to
// scorestats.json, over the last ones. A thread of FST's own looks at that file's size and time
// once a second and copies each new one to the end of FST.plays, next to the dll, one play to a
// line, so Truss (or anything else) can read the plays it wasn't open for.
// Nothing in the game is patched or called for this, so it doesn't depend on the game's build.
// The game's file is only read, and only once it has stopped changing.
// FST_PLAYS=0 turns this off.
static wchar_t g_playsPath[MAX_PATH];
static constexpr size_t kResultsMax = 4 << 20;     // a results file is a few KB
static constexpr size_t kPlaysMax = 8 << 20;       // over this when the game starts, the oldest half goes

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
    std::wstring dir(g_playsPath);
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
    std::string last = open_plays();
    logf("play history ready (FST.plays)");
    WIN32_FILE_ATTRIBUTE_DATA before = {}, done = {};
    auto same = [](const WIN32_FILE_ATTRIBUTE_DATA& a, const WIN32_FILE_ATTRIBUTE_DATA& b) {
        return CompareFileTime(&a.ftLastWriteTime, &b.ftLastWriteTime) == 0 && a.nFileSizeLow == b.nFileSizeLow && a.nFileSizeHigh == b.nFileSizeHigh;
    };
    std::wstring results;
    bool warned = false;
    for (unsigned n = 0;; n++) {
        if (n % 60 == 0) results = results_path();  // the game makes its folders the first time it runs
        WIN32_FILE_ATTRIBUTE_DATA now = {};
        if (!results.empty() && GetFileAttributesExW(results.c_str(), GetFileExInfoStandard, &now) && !same(now, done)) {
            std::string json, line;
            // The same as a second ago: the game has finished writing it.
            if (same(now, before) && read_whole(results.c_str(), kResultsMax, json) && !(line = one_line(json)).empty()) {
                // (The first one read may be the last play of the time before.)
                if (line == last || write_whole(g_playsPath, FILE_APPEND_DATA, OPEN_ALWAYS, line + '\n')) {
                    if (line != last) logf("play kept in FST.plays");
                    last = std::move(line);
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
    wchar_t v[4];
    if (GetEnvironmentVariableW(L"FST_PLAYS", v, 4) && v[0] == L'0') { logf("play history: off (FST_PLAYS=0)"); return; }
    if (HANDLE t = CreateThread(nullptr, 0, plays_thread, nullptr, 0, nullptr)) CloseHandle(t);
}
