// fst_prefetch.h: part of fst.cpp, split out only to keep files small. It is included by
// fst.cpp at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: reading song files ahead of the scan, the Songs tree snapshot and folder listings.

// ---------------------------------------------------------------- file prefetch
// During a full scan the game reads, per song folder and on the scan thread:
//   song.ini   via ReadAllText  (RVA 0x54f80: open, read all, detect BOM, Encoding.GetString)
//   the chart  via ReadAllBytes (RVA 0x56820: open, read all)
// and later MD5s the chart bytes (taken from its FileCache).
// Background threads walk the scanner's folder set in the same order the
// game does, a bounded distance ahead, and read song.ini / notes.mid /
// notes.chart into memory (MD5ing charts and running midscan/chartscan on
// them; the chart step only uses that answer for the exact bytes it was
// given, compared with memcmp). When the game asks for one of
// those exact paths, it gets the same bytes without touching the disk;
// ReadAllText still decodes them with the game's own BOM detection and
// Encoding.GetString. Each prefetched file is handed out once; any second
// read, any file the prefetcher didn't read cleanly, and anything outside a
// full scan goes to the game's own code. The MD5 shortcut is used only when
// the bytes being hashed compare equal (memcmp) to the prefetched chart.
struct Il2CppString { Il2CppObject obj; int32_t length; char16_t chars[1]; };
struct ByteSpan { const uint8_t* ptr; int32_t len; };
struct EncodingInfoRet { Il2CppObject* encoding; int32_t preamble; int32_t pad; };

static constexpr uintptr_t RVA_Collect = 0x385f20;      // void (Scanner*, MI*): fills the folder set
static const uint8_t kCollectPrologue[5] = {0x48, 0x89, 0x4c, 0x24, 0x08};
static constexpr size_t kScannerPathSet = 0x90;        // HashSet<string>
static constexpr uintptr_t RVA_ReadAllText = 0x14b260;  // string (string path, MI*)
static const uint8_t kReadAllTextPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x10};
static constexpr uintptr_t RVA_ReadAllBytes = 0x14ca40; // byte[] (string path, MI*)
static const uint8_t kReadAllBytesPrologue[11] = {0x40, 0x53, 0x56, 0x57, 0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00};
static constexpr uintptr_t RVA_DetectEncoding = 0x139550; // EncodingInfoRet* (EncodingInfoRet* ret, ByteSpan*, MI*)
static constexpr uintptr_t RVA_EncodingGetString = 0x19ab400; // string (Encoding*, ByteSpan*, MI*)

using CollectFn = void (*)(Il2CppObject*, void*);
using ReadTextFn = Il2CppString* (*)(Il2CppString*, void*);
using ReadBytesFn = Il2CppArray* (*)(Il2CppString*, void*);
using DetectFn = EncodingInfoRet* (*)(EncodingInfoRet*, ByteSpan*, void*);
using GetStringFn = Il2CppString* (*)(Il2CppObject*, ByteSpan*, void*);
static CollectFn orig_Collect;
static ReadTextFn orig_ReadAllText;
static ReadBytesFn orig_ReadAllBytes;
static DetectFn game_DetectEncoding;
static GetStringFn game_GetString;
static Il2CppArray* (*p_array_new)(void* elemClass, uintptr_t n);
static void* (*p_get_corlib)();
static void* (*p_class_from_name)(void* image, const char* ns, const char* name);
static void* g_byteClass;
static void* g_stringClass;

struct PfFile {
    int idx = 0;
    bool chart = false;
    bool mid = false;       // notes.mid (else notes.chart)
    bool scanned = false;   // scan holds midscan/chartscan's answer for data
    std::vector<uint8_t> data;
    uint8_t md5[16];
    midscan::Result scan;
};
struct Prefetch {
    std::vector<std::u16string> folders;
    std::mutex mu;
    std::condition_variable cv;
    std::unordered_map<std::u16string, std::unique_ptr<PfFile>> files;
    struct Listing { int idx; std::vector<std::u16string> names; };
    std::unordered_map<std::u16string, Listing> listings;  // folder -> its files, in the OS's order
    size_t bytes = 0;
    int consumer = -1;   // highest folder index the game has asked about
    int takes = 0;
    bool stop = false;
    std::atomic<int> next{0};          // next folder index a worker takes
    std::vector<std::thread> ths;
    std::atomic<uint64_t> textHits{0}, bytesHits{0}, md5Hits{0}, misses{0}, listServed{0}, listMiss{0};
};
static std::atomic<Prefetch*> g_pf{nullptr};
static thread_local bool t_inScanLoop = false;
static thread_local bool t_inCollect = false;  // inside the folder collection (hk_Collect)
static std::unordered_set<std::u16string> g_unchangedFolders;  // folders taken from the song cache (pf_start; see WriteHint)
static std::u16string dir_key(const char16_t* s, size_t n);
static uint64_t g_existsHits = 0, g_existsAsked = 0;  // its exists checks (hk_MonoIOExists)
static thread_local std::unique_ptr<PfFile> t_lastChart;  // chart last served to ReadAllBytes (for the MD5 compare)
// Several workers read ahead of the scan (each takes the next folder), so the scan
// thread finds song.ini, the chart, its MD5 and the chart reader's answer ready.
static constexpr int kAheadFolders = 384;
static constexpr size_t kMaxBytes = 512u << 20;

static std::u16string pf_key(const char16_t* s, size_t n) {
    std::u16string k(s, n);
    for (auto& c : k) if (c == u'/') c = u'\\';
    if (!k.empty()) CharLowerBuffW((LPWSTR)k.data(), (DWORD)k.size());
    return k;
}

static bool read_whole(const std::u16string& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW((LPCWSTR)path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < (64ll << 20);
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        size_t got = 0;
        while (ok && got < out.size()) {
            DWORD n = 0;
            ok = ReadFile(h, out.data() + got, (DWORD)(out.size() - got), &n, nullptr) && n > 0;
            got += n;
        }
        // the file must end where its size said it does
        uint8_t extra; DWORD n2 = 1;
        if (ok && ReadFile(h, &extra, 1, &n2, nullptr) && n2 != 0) ok = false;
    }
    CloseHandle(h);
    return ok;
}

static bool ends_with_i(const std::u16string& s, const char16_t* suf) {
    size_t n = std::char_traits<char16_t>::length(suf);
    return s.size() >= n && pf_key(s.data() + s.size() - n, n) == suf;
}

static void pf_worker(Prefetch* p) {
    for (;;) {
        int i = p->next.fetch_add(1);
        if (i >= (int)p->folders.size()) return;
        {
            std::unique_lock<std::mutex> lk(p->mu);
            p->cv.wait(lk, [&] { return p->stop || (i <= p->consumer + kAheadFolders && p->bytes < kMaxBytes); });
            if (p->stop) return;
        }
        const std::u16string& folder = p->folders[i];
        if (ends_with_i(folder, u".sng") || ends_with_i(folder, u".srb")) continue;
        std::u16string pattern = folder + u"\\*";
        WIN32_FIND_DATAW fd;
        HANDLE fh = FindFirstFileExW((LPCWSTR)pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (fh == INVALID_HANDLE_VALUE) continue;
        Prefetch::Listing listing{i, {}};
        bool listed = true;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            listing.names.emplace_back((const char16_t*)fd.cFileName);
            std::u16string name = pf_key((const char16_t*)fd.cFileName, std::char_traits<wchar_t>::length(fd.cFileName));
            bool chart = name == u"notes.mid" || name == u"notes.chart";
            if (!chart && name != u"song.ini") continue;
            std::u16string path = folder + u"\\" + (const char16_t*)fd.cFileName;
            auto f = std::make_unique<PfFile>();
            f->idx = i; f->chart = chart; f->mid = name == u"notes.mid";
            if (!read_whole(path, f->data)) continue;
            if (chart && BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, f->data.data(), (ULONG)f->data.size(), f->md5, 16) != 0) continue;
            if (chart) {
                f->scan = f->mid ? midscan::scan(f->data.data(), f->data.size()) : chartscan::scan(f->data.data(), f->data.size());
                f->scanned = true;
            }
            std::u16string key = pf_key(path.data(), path.size());
            std::lock_guard<std::mutex> lk(p->mu);
            p->bytes += f->data.size();
            auto old = p->files.find(key);
            if (old != p->files.end()) { p->bytes -= old->second->data.size(); }
            p->files[key] = std::move(f);
        } while (FindNextFileW(fh, &fd));
        if (GetLastError() != ERROR_NO_MORE_FILES) listed = false;  // listing cut short: let the game list it
        FindClose(fh);
        if (listed) {
            std::lock_guard<std::mutex> lk(p->mu);
            p->listings[pf_key(folder.data(), folder.size())] = std::move(listing);
        }
    }
}

// Hand out a prefetched file once (removes it).
static std::unique_ptr<PfFile> pf_take(Prefetch* p, Il2CppString* path) {
    if (!path || path->length <= 0) return nullptr;
    std::u16string key = pf_key(path->chars, (size_t)path->length);
    std::unique_ptr<PfFile> f;
    {
        std::lock_guard<std::mutex> lk(p->mu);
        auto it = p->files.find(key);
        if (it == p->files.end()) { p->misses++; return nullptr; }
        f = std::move(it->second);
        p->files.erase(it);
        p->bytes -= f->data.size();
        if (f->idx > p->consumer) p->consumer = f->idx;
        if (++p->takes % 64 == 0) {  // drop what the scan has passed (folders it never asked for)
            for (auto it = p->listings.begin(); it != p->listings.end();)
                it = it->second.idx < p->consumer - 2 ? p->listings.erase(it) : std::next(it);
            for (auto it = p->files.begin(); it != p->files.end();) {
                if (it->second->idx < p->consumer - 2) { p->bytes -= it->second->data.size(); it = p->files.erase(it); }
                else ++it;
            }
        }
    }
    p->cv.notify_all();
    return f;
}

// Folders already in the library (loaded from songcache.bin): the scan loop skips those it
// finds unchanged, so on a rescan the read-ahead only takes the others.
static constexpr uintptr_t RVA_LibraryListOwner = 0x3cabc38;  // static field 0: List<SongEntry>
static constexpr size_t kSongEntryFolder = 0x30;
static int library_folders(std::vector<std::u16string>& out) {
    __try {
        void* cls = *(void**)(g_base + RVA_LibraryListOwner);
        if (!cls || !*(int32_t*)((uint8_t*)cls + 0xe0)) return 1;  // not initialised: empty
        void* statics = *(void**)((uint8_t*)cls + 0xb8);
        Il2CppObject* list = statics ? *(Il2CppObject**)statics : nullptr;
        Il2CppArray* items = list ? *(Il2CppArray**)((uint8_t*)list + 0x10) : nullptr;
        int32_t size = list ? *(int32_t*)((uint8_t*)list + 0x18) : 0;
        if (!items || size <= 0 || (uintptr_t)size > items->max_length) return 1;
        auto** e = (Il2CppObject**)((uint8_t*)items + kArrayData);
        for (int32_t i = 0; i < size; i++) {
            Il2CppString* f = e[i] ? *(Il2CppString**)((uint8_t*)e[i] + kSongEntryFolder) : nullptr;
            if (f && f->length > 0) out.emplace_back(f->chars, (size_t)f->length);
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static void pf_start(Il2CppObject* scanner) {
    auto* set = at<Il2CppObject*>(scanner, kScannerPathSet);
    if (!set) return;
    // HashSet<string>: _slots 0x18, _count 0x20, _lastIndex 0x24; slot = {int hashCode; int next; string value}
    auto* slotsArr = at<Il2CppArray*>(set, 0x18);
    int32_t count = at<int32_t>(set, 0x20), lastIndex = at<int32_t>(set, 0x24);
    if (!slotsArr || lastIndex < 0 || (uintptr_t)lastIndex > slotsArr->max_length) { logf("prefetch: unexpected HashSet layout; off"); return; }
    struct HSlot { int32_t hashCode; int32_t next; Il2CppString* value; };
    auto* hs = (HSlot*)((uint8_t*)slotsArr + kArrayData);
    auto* p = new Prefetch();
    for (int32_t i = 0; i < lastIndex; i++)
        if (hs[i].hashCode >= 0 && hs[i].value) p->folders.emplace_back(hs[i].value->chars, (size_t)hs[i].value->length);
    if ((int32_t)p->folders.size() != count) { logf("prefetch: walked %zu of %d paths; off", p->folders.size(), count); delete p; return; }
    size_t all = p->folders.size();
    std::vector<std::u16string> lib;
    if (library_folders(lib) && !lib.empty()) {
        std::unordered_set<std::u16string> cached;
        cached.reserve(lib.size() * 2);
        for (auto& f : lib) cached.insert(pf_key(f.data(), f.size()));
        g_unchangedFolders.clear();
        for (auto& f : lib) g_unchangedFolders.insert(dir_key(f.data(), f.size()));
        std::vector<std::u16string> rest;
        for (auto& f : p->folders) if (!cached.count(pf_key(f.data(), f.size()))) rest.push_back(std::move(f));
        p->folders = std::move(rest);
    }
    if (!g_byteClass && p_get_corlib && p_class_from_name) g_byteClass = p_class_from_name(p_get_corlib(), "System", "Byte");
    if (!g_stringClass && p_get_corlib && p_class_from_name) g_stringClass = p_class_from_name(p_get_corlib(), "System", "String");
    unsigned n = std::max(2u, std::min(8u, std::thread::hardware_concurrency() / 2));
    for (unsigned i = 0; i < n; i++) p->ths.emplace_back(pf_worker, p);
    g_pf = p;
    logf("prefetch: started for %zu folders on %u threads (%zu already in the song cache)", p->folders.size(), n, all - p->folders.size());
}

static void pf_stop() {
    Prefetch* p = g_pf.exchange(nullptr);
    if (!p) return;
    { std::lock_guard<std::mutex> lk(p->mu); p->stop = true; }
    p->cv.notify_all();
    for (auto& t : p->ths) t.join();
    t_lastChart.reset();
    logf("prefetch: song.ini served %llu, charts served %llu, MD5 reused %llu, not prefetched %llu; folder listings served %llu, listed by the game %llu",
         (unsigned long long)p->textHits, (unsigned long long)p->bytesHits, (unsigned long long)p->md5Hits,
         (unsigned long long)p->misses, (unsigned long long)p->listServed, (unsigned long long)p->listMiss);
    delete p;
}

static void hk_Collect(Il2CppObject* self, void* mi) {
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    {
        struct Guard { ~Guard() { t_inCollect = false; } } guard;
        t_inCollect = true;
        orig_Collect(self, mi);
    }
    QueryPerformanceCounter(&t1);
    Il2CppObject* set = at<Il2CppObject*>(self, kScannerPathSet);
    logf("folder collection: %.2f s, %d paths; folder checks answered from the snapshot %llu, asked the OS %llu",
         (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart, set ? at<int32_t>(set, 0x20) : -1,
         (unsigned long long)g_existsHits, (unsigned long long)g_existsAsked);
    g_existsHits = g_existsAsked = 0;
    if (t_inScanLoop && !g_pf) pf_start(self);
}

static Il2CppString* hk_ReadAllText(Il2CppString* path, void* mi) {
    Prefetch* p = g_pf.load(std::memory_order_acquire);
    if (!p || !t_inScanLoop) return orig_ReadAllText(path, mi);
    auto f = pf_take(p, path);
    if (!f) return orig_ReadAllText(path, mi);
    ByteSpan all{f->data.data(), (int32_t)f->data.size()};
    EncodingInfoRet det{};
    EncodingInfoRet* r = game_DetectEncoding(&det, &all, nullptr);
    if (!r || !r->encoding || r->preamble < 0 || r->preamble > all.len) return orig_ReadAllText(path, mi);
    ByteSpan body{all.ptr + r->preamble, all.len - r->preamble};
    Il2CppString* s = game_GetString(r->encoding, &body, nullptr);
    p->textHits++;
    return s;
}

static Il2CppArray* hk_ReadAllBytes(Il2CppString* path, void* mi) {
    Prefetch* p = g_pf.load(std::memory_order_acquire);
    if (!p || !t_inScanLoop || !g_byteClass) return orig_ReadAllBytes(path, mi);
    auto f = pf_take(p, path);
    if (!f) return orig_ReadAllBytes(path, mi);
    Il2CppArray* a = p_array_new(g_byteClass, f->data.size());
    if (!a) return orig_ReadAllBytes(path, mi);
    std::copy(f->data.begin(), f->data.end(), (uint8_t*)a + kArrayData);  // the array was made this size
    p->bytesHits++;
    if (f->chart) t_lastChart = std::move(f);
    return a;
}

// ---------------------------------------------------------------- Songs tree snapshot
// A scan starts by loading songcache.bin (RVA 0xc60b0), which checks each
// cached song's song.ini and chart on disk one call at a time, then walks the
// whole Songs tree with Directory.EnumerateFiles(root, "*", recursive options)
// to find song folders, then lists each folder again in the scan loop. FST
// lists the Songs tree once when the cache load starts, on several threads,
// and answers those three from it:
//   - FileSystem.FillAttributeInfo for files in the tree (the cache load);
//     the first 300 answers are compared with GetFileAttributesEx;
//   - the recursive EnumerateFiles, in the same order the game's enumerator
//     produces (breadth-first, each folder in the OS's order); the first one
//     each session is compared with the game's own walk;
//   - the per-folder EnumerateFiles in the scan loop (checked as below).
// Any difference switches that part off for the rest of the session.
static constexpr uintptr_t RVA_CacheLoad = 0x386d80;          // void (Scanner*, bool, MI*)
static const uint8_t kCacheLoadPrologue[9] = {0x88, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4c, 0x24, 0x08};
static constexpr uintptr_t RVA_EnumerateFiles3 = 0x1b18130;  // IEnumerable<string> (string, string, EnumerationOptions, MI*)
static const uint8_t kEnumerateFiles3Prologue[7] = {0x48, 0x83, 0xec, 0x38, 0x4d, 0x8b, 0xc8};
static constexpr uintptr_t RVA_GlobalVariablesTypeInfo = 0x3cfe378;  // static field 1 (0x8) = instance; +0x98 = List<string> song folders
using CacheLoadFn = void (*)(Il2CppObject*, bool, void*);
using EnumFiles3Fn = Il2CppObject* (*)(Il2CppString*, Il2CppString*, Il2CppObject*, void*);
static CacheLoadFn orig_CacheLoad;
static EnumFiles3Fn orig_EnumerateFiles3;

struct SnapEnt { std::u16string name; WIN32_FILE_ATTRIBUTE_DATA data; };
struct SnapDir { std::vector<SnapEnt> ents; bool ok = false; };
struct Snapshot {
    std::unordered_map<std::u16string, SnapDir> dirs;                       // pf_key of the folder path
    std::unordered_map<std::u16string, WIN32_FILE_ATTRIBUTE_DATA> files;    // pf_key of the file path (files only)
    std::unordered_map<std::u16string, WIN32_FILE_ATTRIBUTE_DATA> subdirs;  // folders, as their parent lists them
    bool complete = true;
    std::vector<std::pair<std::u16string, DWORD>> failed;  // first few folders that couldn't be listed
    DWORD thread = 0;
    ULONGLONG created = 0;
    std::atomic<ULONGLONG> lastUse{0};
};
static std::atomic<Snapshot*> g_snap{nullptr};
static std::atomic<bool> g_snapAttrOff{false}, g_snapWalkOff{false};
static std::atomic<int> g_snapAttrChecked{0}, g_snapDirChecked{0};
static std::atomic<bool> g_snapDirOff{false};
static const bool g_snapEnabled = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"FST_SNAPSHOT", v, 4) && v[0] == L'0'); }();
static std::atomic<uint64_t> g_dirListHits{0};
static std::atomic<bool> g_snapWalkVerified{false};
static std::atomic<int> g_walkPassed{0};  // folder walk checked against the game's (this session or saved in FST.midcheck)
static void mid_check_save();
static std::atomic<uint64_t> g_snapAttrHits{0}, g_snapListHits{0};
static constexpr int kSnapAttrChecks = 300;

static void snap_free() { delete g_snap.exchange(nullptr); }

// For the song cache write at the end of a scan: the write looks up the times of every
// song.ini and chart (about 64,000 on a 31,000-chart library). For folders the game took
// from the song cache, it didn't read or write anything during the scan, so the snapshot
// taken when the scan started already has those times. The rest are asked of the OS.
// When the game's song.ini write-back (WriteIni, 0x31da20, the only place a scan writes into
// song folders) is hooked, every folder it didn't write to during the scan qualifies, so full
// scans benefit too; if that hook isn't in place, only folders taken from the cache do. Times
// from the start of the scan are also the safe choice for a file another program changes
// during the scan: the next scan sees the newer time and reads that song again.
struct WriteHint {
    std::unordered_map<std::u16string, WIN32_FILE_ATTRIBUTE_DATA> files;  // dir_key of the file path
    std::unordered_set<std::u16string> unchanged;                          // dir_key of folders taken from the cache
    std::unordered_set<std::u16string> written;                            // dir_key of folders WriteIni wrote to
    bool allButWritten = false;                                            // qualify every folder not in `written`
    ULONGLONG at = 0;
    bool qualifies(const std::u16string& folder) const {
        return allButWritten ? !written.count(folder) : unchanged.count(folder) != 0;
    }
};
static constexpr uintptr_t RVA_WriteIni = 0x15aab0;  // void (SongEntry*, bool create, bool, MI*)
static const uint8_t kWriteIniPrologue[10] = {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x20};
using WriteIniFn = void (*)(Il2CppObject*, bool, bool, void*);
static WriteIniFn orig_WriteIni;
static std::mutex g_writtenMu;
static std::unordered_set<std::u16string> g_written;  // folders WriteIni wrote to since the last cache write

static void hk_WriteIni(Il2CppObject* song, bool a, bool b, void* mi) {
    if (song) {
        if (Il2CppString* f = at<Il2CppString*>(song, kSongEntryFolder); f && f->length > 0) {
            std::lock_guard<std::mutex> lk(g_writtenMu);
            g_written.insert(dir_key(f->chars, (size_t)f->length));
        }
    }
    orig_WriteIni(song, a, b, mi);
}
static std::atomic<WriteHint*> g_writeHint{nullptr};
static std::atomic<int> g_writeHintChecked{0};
static std::atomic<bool> g_writeHintOff{false};

static void keep_for_write() {
    delete g_writeHint.exchange(nullptr);
    Snapshot* sn = g_snap.load(std::memory_order_acquire);
    std::unordered_set<std::u16string> unchanged = std::move(g_unchangedFolders);
    g_unchangedFolders.clear();
    bool allButWritten = orig_WriteIni != nullptr;
    if (g_writeHintOff || g_snapAttrOff || !sn || sn->thread != GetCurrentThreadId() || !sn->complete || (!allButWritten && unchanged.empty())) return;
    auto* h = new WriteHint();
    h->files = std::move(sn->files);
    h->unchanged = std::move(unchanged);
    h->allButWritten = allButWritten;
    {
        std::lock_guard<std::mutex> lk(g_writtenMu);
        h->written = std::move(g_written);
        g_written.clear();
    }
    if (!h->written.empty()) logf("song.ini written back by this scan in %zu folders (their times are asked of Windows)", h->written.size());
    h->at = GetTickCount64();
    g_writeHint.store(h, std::memory_order_release);
}

static thread_local bool t_snapWanted = false;
static thread_local bool t_inCacheLoad = false;
// The snapshot (listing every song folder) takes about half a second on a big library,
// so it is only taken once a load has asked about kSnapMinChecks files under the song
// roots; a startup load that checks a handful of songs asks Windows directly.
static constexpr int kSnapMinChecks = 500;
static thread_local int t_preSnapChecks = 0;
static Snapshot* build_snapshot();

// The snapshot, if it belongs to this thread's scan (taken now if this scan wants one and has none yet).
static Snapshot* my_snap() {
    Snapshot* sn = g_snap.load(std::memory_order_acquire);
    if ((!sn || sn->thread != GetCurrentThreadId()) && t_snapWanted) { t_snapWanted = false; sn = build_snapshot(); }
    if (!sn || sn->thread != GetCurrentThreadId()) return nullptr;
    sn->lastUse = GetTickCount64();
    return sn;
}

static std::u16string dir_key(const char16_t* s, size_t n) {
    while (n > 3 && (s[n - 1] == u'\\' || s[n - 1] == u'/')) n--;
    return pf_key(s, n);
}

static Snapshot* take_snapshot(const std::vector<std::u16string>& roots) {
    auto* sn = new Snapshot();
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::u16string> q;
    int busy = 0;
    size_t ndirs = 0;
    bool abort = false;
    for (const auto& r : roots) {
        size_t n = r.size();
        while (n > 3 && (r[n - 1] == u'\\' || r[n - 1] == u'/')) n--;
        q.emplace_back(r.substr(0, n));
    }
    auto worker = [&] {
        for (;;) {
            std::u16string dir;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [&] { return abort || !q.empty() || busy == 0; });
                if (abort || q.empty()) return;
                dir = std::move(q.front());
                q.pop_front();
                busy++;
            }
            SnapDir sd;
            std::vector<std::u16string> subs;
            // \\?\ form, so folders past MAX_PATH can be listed too (the game's own code handles those)
            std::u16string pattern = dir + u"\\*";
            for (auto& c : pattern) if (c == u'/') c = u'\\';
            if (pattern.size() > 2 && pattern[1] == u':') pattern.insert(0, u"\\\\?\\");
            else if (pattern.compare(0, 2, u"\\\\") == 0 && pattern.compare(0, 4, u"\\\\?\\") != 0) pattern.replace(0, 2, u"\\\\?\\UNC\\");
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileExW((LPCWSTR)pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            DWORD err = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    const char16_t* nm = (const char16_t*)fd.cFileName;
                    bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    if (isDir && nm[0] == u'.' && (nm[1] == 0 || (nm[1] == u'.' && nm[2] == 0))) continue;
                    SnapEnt e;
                    e.name = nm;
                    e.data.dwFileAttributes = fd.dwFileAttributes;
                    e.data.ftCreationTime = fd.ftCreationTime;
                    e.data.ftLastAccessTime = fd.ftLastAccessTime;
                    e.data.ftLastWriteTime = fd.ftLastWriteTime;
                    e.data.nFileSizeHigh = fd.nFileSizeHigh;
                    e.data.nFileSizeLow = fd.nFileSizeLow;
                    if (isDir) subs.push_back(dir + u"\\" + e.name);
                    sd.ents.push_back(std::move(e));
                } while (FindNextFileW(h, &fd));
                err = GetLastError();
                sd.ok = err == ERROR_NO_MORE_FILES;
                FindClose(h);
            }
            {
                std::lock_guard<std::mutex> lk(mu);
                if (!sd.ok) { sn->complete = false; if (sn->failed.size() < 5) sn->failed.emplace_back(dir, err); }
                for (auto& sub : subs) q.push_back(std::move(sub));
                if (++ndirs > 2000000) abort = true;  // a link loop, most likely
                sn->dirs.emplace(dir_key(dir.data(), dir.size()), std::move(sd));
                busy--;
            }
            cv.notify_all();
        }
    };
    unsigned n = std::max(2u, std::min(12u, std::thread::hardware_concurrency()));
    std::vector<std::thread> ths;
    for (unsigned i = 0; i < n; i++) ths.emplace_back(worker);
    for (auto& t : ths) t.join();
    if (abort) { delete sn; return nullptr; }
    size_t nfiles = 0;
    for (auto& kv : sn->dirs) nfiles += kv.second.ents.size();
    sn->files.reserve(nfiles);
    for (auto& kv : sn->dirs)
        for (auto& e : kv.second.ents)
            (e.data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? sn->subdirs : sn->files)
                .emplace(kv.first + u"\\" + pf_key(e.name.data(), e.name.size()), e.data);
    return sn;
}

// The path in the form Windows takes for any length (what .NET does for long paths).
static std::u16string os_path(std::u16string p) {
    for (auto& c : p) if (c == u'/') c = u'\\';
    if (p.size() >= MAX_PATH - 12 && p.size() > 2 && p[1] == u':') p.insert(0, u"\\\\?\\");
    return p;
}

static std::vector<std::u16string> song_roots() {
    std::vector<std::u16string> out;
    void* cls = *(void**)(g_base + RVA_GlobalVariablesTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    Il2CppObject* gv = statics ? at<Il2CppObject*>(statics, 0x8) : nullptr;
    Il2CppObject* list = gv ? at<Il2CppObject*>(gv, 0x98) : nullptr;
    Il2CppArray* items = list ? at<Il2CppArray*>(list, 0x10) : nullptr;
    int32_t size = list ? at<int32_t>(list, 0x18) : 0;
    if (!items || size <= 0 || (uintptr_t)size > items->max_length) return out;
    auto** e = (Il2CppString**)((uint8_t*)items + kArrayData);
    for (int32_t i = 0; i < size; i++)
        if (e[i] && e[i]->length > 0) out.emplace_back(e[i]->chars, (size_t)e[i]->length);
    return out;
}

// Builds the snapshot for this thread's scan (called the first time something needs it).
static Snapshot* build_snapshot() {
    std::vector<std::u16string> roots = song_roots();
    if (roots.empty()) return nullptr;
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    Snapshot* sn = take_snapshot(roots);
    QueryPerformanceCounter(&t1);
    if (!sn) { logf("songs snapshot: too many folders (a link loop?); not used"); return nullptr; }
    sn->thread = GetCurrentThreadId();
    sn->created = sn->lastUse = GetTickCount64();
    logf("songs snapshot: %zu folders, %zu files in %.2f s%s", sn->dirs.size(), sn->files.size(),
         (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart, sn->complete ? "" : " (some folders couldn't be listed)");
    for (auto& fl : sn->failed) {
        std::string u8;
        for (char16_t c : fl.first) u8 += c < 128 ? (char)c : '?';
        logf("  couldn't list %s (error %lu)", u8.c_str(), fl.second);
    }
    delete g_snap.exchange(sn);
    return sn;
}

static void hk_CacheLoad(Il2CppObject* self, bool arg, void* mi) {
    snap_free();
    t_snapWanted = g_snapEnabled;  // a scan may follow; the snapshot is taken when first needed
    t_preSnapChecks = 0;
    uint64_t h0 = g_snapAttrHits, d0 = g_dirListHits;
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    struct Guard { ~Guard() { t_inCacheLoad = false; } } guard;
    t_inCacheLoad = true;
    orig_CacheLoad(self, arg, mi);
    QueryPerformanceCounter(&t1);
    logf("song cache load (%d): %.2f s, file and folder checks answered from the snapshot %llu, folder listings %llu", (int)arg,
         (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart, (unsigned long long)(g_snapAttrHits - h0),
         (unsigned long long)(g_dirListHits - d0));
}

// Called from the menu code: a snapshot nobody has used for a minute isn't needed any more.
static void snap_expire() {
    Snapshot* sn = g_snap.load(std::memory_order_acquire);
    if (sn && GetTickCount64() - sn->lastUse > 60000) delete g_snap.exchange(nullptr);
}

static bool under_song_root(Il2CppString* path) {
    std::u16string k = pf_key(path->chars, (size_t)path->length);
    for (auto& r : song_roots()) {
        std::u16string rk = dir_key(r.data(), r.size());
        if (k.size() > rk.size() && k.compare(0, rk.size(), rk) == 0 && k[rk.size()] == u'\\') return true;
    }
    return false;
}

static bool snap_answer_attr(Il2CppString* path, WIN32_FILE_ATTRIBUTE_DATA* data) {
    if (g_snapAttrOff || !path || !data || path->length <= 0) return false;
    if (t_snapWanted && !under_song_root(path)) return false;  // don't take the snapshot for files outside the Songs folders
    if (t_snapWanted && !g_snap.load(std::memory_order_acquire) && ++t_preSnapChecks <= kSnapMinChecks) return false;
    Snapshot* sn = my_snap();
    if (!sn) return false;
    std::u16string key = dir_key(path->chars, (size_t)path->length);
    auto it = sn->files.find(key);
    if (it == sn->files.end()) {
        // Folders: only while the cache is loading, which only asks whether each song folder
        // exists (a folder's times as listed by its parent can lag behind, so they aren't trusted).
        if (!t_inCacheLoad || g_snapDirOff) return false;
        auto d = sn->subdirs.find(key);
        if (d == sn->subdirs.end()) return false;
        if (g_snapDirChecked.load() < kSnapAttrChecks) {
            g_snapDirChecked++;
            WIN32_FILE_ATTRIBUTE_DATA real;
            std::u16string p = os_path(std::u16string(path->chars, (size_t)path->length));
            if (!GetFileAttributesExW((LPCWSTR)p.c_str(), GetFileExInfoStandard, &real) || real.dwFileAttributes != d->second.dwFileAttributes) {
                g_snapDirOff = true;
                logf("snapshot folder-check self-check FAILED; the game checks folders itself from now on");
                return false;
            }
            if (g_snapDirChecked.load() == kSnapAttrChecks) logf("snapshot folder-check self-check passed (%d folders)", kSnapAttrChecks);
        }
        *data = d->second;
        g_snapAttrHits++;
        return true;
    }
    if (g_snapAttrChecked.load() < kSnapAttrChecks) {
        g_snapAttrChecked++;
        std::u16string p = os_path(std::u16string(path->chars, (size_t)path->length));
        WIN32_FILE_ATTRIBUTE_DATA real;
        const WIN32_FILE_ATTRIBUTE_DATA& m = it->second;
        bool same = GetFileAttributesExW((LPCWSTR)p.c_str(), GetFileExInfoStandard, &real) &&
                    real.dwFileAttributes == m.dwFileAttributes && real.nFileSizeHigh == m.nFileSizeHigh &&
                    real.nFileSizeLow == m.nFileSizeLow &&
                    memcmp(&real.ftLastWriteTime, &m.ftLastWriteTime, sizeof(FILETIME)) == 0 &&
                    memcmp(&real.ftCreationTime, &m.ftCreationTime, sizeof(FILETIME)) == 0;
        if (!same) {
            g_snapAttrOff = true;
            logf("snapshot file-check self-check FAILED; the game checks files itself from now on");
            return false;
        }
        if (g_snapAttrChecked.load() == kSnapAttrChecks) logf("snapshot file-check self-check passed (%d files)", kSnapAttrChecks);
    }
    *data = it->second;
    g_snapAttrHits++;
    return true;
}

// Each new SongEntry (ctor 0x326e70) calls File.GetAttributes on its folder (or .sng file)
// and only looks at the directory bit. During the scan loop FST answers from the snapshot:
// files from its file list, folders as their parent listed them (attributes, unlike a
// folder's times, are current there). Only plain absolute paths of under MAX_PATH
// characters; anything else, or anything not in the snapshot, goes to the game. The first
// 300 answers are compared with the game's own; any difference switches this off.
static constexpr uintptr_t RVA_FileGetAttributes = 0x1b1f480;  // FileAttributes (string path, MI*)
static const uint8_t kFileGetAttributesPrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x20};
using GetAttrsFn = int32_t (*)(Il2CppString*, void*);
static GetAttrsFn orig_FileGetAttributes;
static std::atomic<int> g_getAttrsChecked{0};
static std::atomic<bool> g_getAttrsOff{false};
static std::atomic<uint64_t> g_getAttrsHits{0};

static bool plain_abs_path(const char16_t* p, size_t n) {
    if (n < 4 || n >= MAX_PATH || p[1] != u':' || (p[2] != u'\\' && p[2] != u'/')) return false;
    if (p[n - 1] == u'\\' || p[n - 1] == u'/') return false;  // a trailing separator means something else to Windows
    for (size_t i = 0; i + 1 < n; i++)
        if ((p[i] == u'\\' || p[i] == u'/') && (p[i + 1] == u'.' || p[i + 1] == u'\\' || p[i + 1] == u'/')) return false;
    for (size_t i = 0; i < n; i++) if (p[i] < 32 || p[i] == u'"' || p[i] == u'<' || p[i] == u'>' || p[i] == u'|' || p[i] == u'?' || p[i] == u'*') return false;
    return true;
}

static int32_t hk_FileGetAttributes(Il2CppString* path, void* mi) {
    if (!t_inScanLoop || g_getAttrsOff || !path || !plain_abs_path(path->chars, (size_t)path->length))
        return orig_FileGetAttributes(path, mi);
    Snapshot* sn = my_snap();
    if (!sn) return orig_FileGetAttributes(path, mi);
    std::u16string key = dir_key(path->chars, (size_t)path->length);
    DWORD attrs;
    if (auto f = sn->files.find(key); f != sn->files.end()) attrs = f->second.dwFileAttributes;
    else if (auto d = sn->subdirs.find(key); d != sn->subdirs.end()) attrs = d->second.dwFileAttributes;
    else return orig_FileGetAttributes(path, mi);
    if (g_getAttrsChecked.load() < kSnapAttrChecks) {
        int c = ++g_getAttrsChecked;
        int32_t real = orig_FileGetAttributes(path, mi);
        if ((DWORD)real != attrs) {
            g_getAttrsOff = true;
            logf("song entry attributes self-check FAILED; the game asks Windows from now on");
            return real;
        }
        if (c == kSnapAttrChecks) logf("song entry attributes self-check passed (%d paths)", kSnapAttrChecks);
    }
    g_getAttrsHits++;
    return (int32_t)attrs;
}

// Folder collection (0xc5250) checks every song folder it finds: for each chart file it
// lowercases the folder's path and asks MonoIO.Exists (via 0x55c20); the answer only picks
// whether the lowercased or the original path goes into the folder set. FST answers "yes"
// for folders in the snapshot; anything else goes to the OS. The first 300 answers are
// compared with the game's own answer; any difference switches this off for the session.
// Paths of MAX_PATH characters or more always go to the game (see below).
static constexpr uintptr_t RVA_MonoIOExists = 0x195a2b0;  // bool (ReadOnlySpan<char>*, MonoIOError*, MI*)
static const uint8_t kMonoIOExistsPrologue[6] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57};
struct CharSpan { const char16_t* p; int32_t len; };
using MonoExistsFn = bool (*)(CharSpan*, int32_t*, void*);
static MonoExistsFn orig_MonoIOExists;
static std::atomic<int> g_existsChecked{0};
static std::atomic<bool> g_existsOff{false};

static bool hk_MonoIOExists(CharSpan* s, int32_t* err, void* mi) {
    if (!t_inCollect || g_existsOff || !s || !s->p || s->len <= 0) return orig_MonoIOExists(s, err, mi);
    size_t n = (size_t)s->len;
    while (n && s->p[n - 1] == 0) n--;
    // The game asks Windows with the plain path, which fails at MAX_PATH and beyond even for
    // folders that exist; the snapshot lists those too, so leave them to the game.
    Snapshot* sn = n && n < MAX_PATH ? my_snap() : nullptr;
    if (sn) {
        std::u16string key = dir_key(s->p, n);
        if (sn->dirs.count(key) || sn->subdirs.count(key)) {
            if (g_existsChecked.load() < kSnapAttrChecks) {
                int c = ++g_existsChecked;
                if (!orig_MonoIOExists(s, err, mi)) {
                    g_existsOff = true;
                    logf("folder-collection exists self-check FAILED; the game checks folders itself from now on");
                    return false;
                }
                if (c == kSnapAttrChecks) logf("folder-collection exists self-check passed (%d folders)", kSnapAttrChecks);
            }
            if (err) *err = 0;
            g_existsHits++;
            return true;
        }
    }
    g_existsAsked++;
    return orig_MonoIOExists(s, err, mi);
}

// ---------------------------------------------------------------- folder listings
// The scan loop calls Directory.EnumerateFiles(folder) for every song folder,
// and the prefetch thread has already listed that folder (FindFirstFileEx,
// same OS order). When it has, we hand the game a string[] of the same full
// paths instead of letting it list the folder again. The first kListChecks
// served folders are also listed by the game's own code and compared; on any
// difference this is switched off for good.
static constexpr uintptr_t RVA_EnumerateFiles = 0x1b181d0;  // IEnumerable<string> (string path, MI*)
static const uint8_t kEnumerateFilesPrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x30};
using EnumFilesFn = Il2CppObject* (*)(Il2CppString*, void*);
static EnumFilesFn orig_EnumerateFiles;
static Il2CppString* (*p_string_new_utf16)(const char16_t*, int32_t);
static void (*p_wbarrier_arr)(void* obj, void** slot, void* value);
static std::atomic<bool> g_listOff{false};
static std::atomic<int> g_listChecked{0};
static constexpr int kListChecks = 200;

static Il2CppArray* make_path_array(Il2CppString* folder, const std::vector<std::u16string>& names) {
    Il2CppArray* arr = p_array_new(g_stringClass, names.size());
    if (!arr) return nullptr;
    char16_t last = folder->length ? folder->chars[folder->length - 1] : 0;
    bool sep = last == u'\\' || last == u'/';
    std::u16string full;
    auto** slots = (void**)((uint8_t*)arr + kArrayData);
    for (size_t i = 0; i < names.size(); i++) {
        full.assign(folder->chars, (size_t)folder->length);
        if (!sep) full += u'\\';
        full += names[i];
        Il2CppString* str = p_string_new_utf16(full.data(), (int32_t)full.size());
        if (!str) return nullptr;
        p_wbarrier_arr(arr, &slots[i], str);
    }
    return arr;
}

// Runs the game's own EnumerateFiles to the end. Returns false if anything unusual happens.
static bool run_enumerable(Il2CppObject* en, std::vector<std::u16string>& out) {
    try {
        if (!en) return false;
        void* ge = il2cpp.class_get_method_from_name(en->klass, "GetEnumerator", 0);
        if (!ge) return false;
        Il2CppObject* it = ((Il2CppObject * (*)(Il2CppObject*, void*))*(void**)ge)(en, ge);
        if (!it) return false;
        void* mn = il2cpp.class_get_method_from_name(it->klass, "MoveNext", 0);
        void* gc = il2cpp.class_get_method_from_name(it->klass, "get_Current", 0);
        void* dp = il2cpp.class_get_method_from_name(it->klass, "Dispose", 0);
        if (!mn || !gc) return false;
        while (((bool (*)(Il2CppObject*, void*))*(void**)mn)(it, mn)) {
            Il2CppString* s = ((Il2CppString * (*)(Il2CppObject*, void*))*(void**)gc)(it, gc);
            if (!s) return false;
            out.emplace_back(s->chars, (size_t)s->length);
        }
        if (dp) ((void (*)(Il2CppObject*, void*))*(void**)dp)(it, dp);
        return true;
    } catch (...) {
        return false;
    }
}

static bool game_listing(Il2CppString* folder, std::vector<std::u16string>& out) {
    try { return run_enumerable(orig_EnumerateFiles(folder, nullptr), out); } catch (...) { return false; }
}

static Il2CppArray* make_string_array(const std::vector<std::u16string>& v) {
    Il2CppArray* arr = p_array_new(g_stringClass, v.size());
    if (!arr) return nullptr;
    auto** slots = (void**)((uint8_t*)arr + kArrayData);
    for (size_t i = 0; i < v.size(); i++) {
        Il2CppString* str = p_string_new_utf16(v[i].data(), (int32_t)v[i].size());
        if (!str) return nullptr;
        p_wbarrier_arr(arr, &slots[i], str);
    }
    return arr;
}

// Directory.EnumerateFiles(root, "*", options) with RecurseSubdirectories, from the snapshot.
static Il2CppObject* hk_EnumerateFiles3(Il2CppString* path, Il2CppString* pattern, Il2CppObject* opts, void* mi) {
    if (!g_stringClass && p_get_corlib && p_class_from_name) g_stringClass = p_class_from_name(p_get_corlib(), "System", "String");
    Snapshot* sn = (g_snapWalkOff || !g_stringClass) ? nullptr : my_snap();
    if (!sn || !sn->complete || !path || path->length <= 0 || !pattern || !opts) return orig_EnumerateFiles3(path, pattern, opts, mi);
    if (pattern->length != 1 || pattern->chars[0] != u'*') return orig_EnumerateFiles3(path, pattern, opts, mi);
    bool recurse = at<uint8_t>(opts, 0x10) != 0, special = at<uint8_t>(opts, 0x24) != 0;
    uint32_t skip = at<uint32_t>(opts, 0x18);
    if (!recurse || special || (skip & FILE_ATTRIBUTE_READONLY)) return orig_EnumerateFiles3(path, pattern, opts, mi);
    std::u16string rootKey = dir_key(path->chars, (size_t)path->length);
    if (!sn->dirs.count(rootKey)) return orig_EnumerateFiles3(path, pattern, opts, mi);
    // Same order as the game's enumerator: breadth-first, each folder's entries in OS order;
    // entries with a skipped attribute are neither returned nor descended into.
    std::u16string base(path->chars, (size_t)path->length);
    char16_t last = base.back();
    if (last != u'\\' && last != u'/') base += u'\\';
    std::vector<std::u16string> out;
    std::deque<std::pair<std::u16string, std::u16string>> q;  // folder key, path relative to the root
    q.emplace_back(rootKey, std::u16string());
    while (!q.empty()) {
        auto [key, rel] = std::move(q.front());
        q.pop_front();
        auto it = sn->dirs.find(key);
        if (it == sn->dirs.end() || !it->second.ok) return orig_EnumerateFiles3(path, pattern, opts, mi);
        for (const SnapEnt& e : it->second.ents) {
            if (skip & e.data.dwFileAttributes) continue;
            if (e.data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                q.emplace_back(key + u"\\" + pf_key(e.name.data(), e.name.size()), rel.empty() ? e.name : rel + u"\\" + e.name);
                continue;
            }
            std::u16string full = base;
            if (!rel.empty()) { full += rel; full += u'\\'; }
            full += e.name;
            out.push_back(std::move(full));
        }
    }
    // Each Songs folder is checked the first time it's walked in a session (an empty result is
    // returned but checked again next time).
    static std::mutex verifiedMu;
    static std::vector<std::u16string> verified;
    bool known;
    { std::lock_guard<std::mutex> lk(verifiedMu); known = std::find(verified.begin(), verified.end(), rootKey) != verified.end(); }
    if (!known && g_walkPassed && !out.empty()) known = true;  // passed before with this FST version
    if (!known) {
        std::vector<std::u16string> theirs;
        bool ok = false;
        try { ok = run_enumerable(orig_EnumerateFiles3(path, pattern, opts, mi), theirs); } catch (...) { ok = false; }
        if (!ok || theirs != out) {
            size_t i = 0;
            while (i < theirs.size() && i < out.size() && theirs[i] == out[i]) i++;
            g_snapWalkOff = true;
            g_walkPassed = 0; mid_check_save();
            logf("folder walk self-check FAILED (%zu vs %zu files, first difference at %zu); the game walks the folders itself from now on",
                 out.size(), theirs.size(), i);
            return orig_EnumerateFiles3(path, pattern, opts, mi);
        }
        if (!out.empty()) { std::lock_guard<std::mutex> lk(verifiedMu); verified.push_back(rootKey); }
        if (!out.empty()) { g_walkPassed = 1; mid_check_save(); }
        logf("folder walk self-check passed (%zu files)", out.size());
    }
    Il2CppArray* arr = make_string_array(out);
    if (!arr) return orig_EnumerateFiles3(path, pattern, opts, mi);
    return (Il2CppObject*)arr;
}

// DirectoryInfo.EnumerateFiles() (the cache load lists every cached song's folder this way):
// FileInfo objects built the way the game's enumerator builds them (FileSystemInfo.Create:
// the internal FileInfo constructor with isNormalized, then the listing's file data).
static constexpr uintptr_t RVA_DirInfoEnumerateFiles = 0x1b17210;  // IEnumerable<FileInfo> (DirectoryInfo*, MI*)
static const uint8_t kDirInfoEnumerateFilesPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x10};
static constexpr uintptr_t RVA_FileInfoCtorInternal = 0x1b19220;  // void (FileInfo*, string originalPath, string fullPath, string fileName, bool isNormalized, MI*)
static constexpr size_t kFsiData = 0x18, kFsiDataInit = 0x3c, kFsiFullPath = 0x40, kFsiOriginalPath = 0x48, kFsiName = 0x50;
using DirEnumFn = Il2CppObject* (*)(Il2CppObject*, void*);
static DirEnumFn orig_DirInfoEnumerateFiles;
static void* g_fileInfoClass;
static std::atomic<bool> g_dirListOff{false};
static std::atomic<int> g_dirListChecked{0};

static bool same_str(Il2CppString* a, Il2CppString* b) {
    return a && b && a->length == b->length && memcmp(a->chars, b->chars, (size_t)a->length * 2) == 0;
}

// Compares the game's own listing with ours, element by element (nothing is kept between steps).
static bool dir_listing_matches(Il2CppObject* self, Il2CppArray* ours) {
    try {
        Il2CppObject* en = orig_DirInfoEnumerateFiles(self, nullptr);
        if (!en) return false;
        void* ge = il2cpp.class_get_method_from_name(en->klass, "GetEnumerator", 0);
        if (!ge) return false;
        Il2CppObject* it = ((Il2CppObject * (*)(Il2CppObject*, void*))*(void**)ge)(en, ge);
        if (!it) return false;
        void* mn = il2cpp.class_get_method_from_name(it->klass, "MoveNext", 0);
        void* gc = il2cpp.class_get_method_from_name(it->klass, "get_Current", 0);
        if (!mn || !gc) return false;
        auto** slots = (Il2CppObject**)((uint8_t*)ours + kArrayData);
        size_t i = 0;
        while (((bool (*)(Il2CppObject*, void*))*(void**)mn)(it, mn)) {
            Il2CppObject* t = ((Il2CppObject * (*)(Il2CppObject*, void*))*(void**)gc)(it, gc);
            if (!t || i >= ours->max_length) return false;
            Il2CppObject* o = slots[i++];
            if (t->klass != o->klass || !same_str(at<Il2CppString*>(t, kFsiFullPath), at<Il2CppString*>(o, kFsiFullPath)) ||
                !same_str(at<Il2CppString*>(t, kFsiOriginalPath), at<Il2CppString*>(o, kFsiOriginalPath)) ||
                !same_str(at<Il2CppString*>(t, kFsiName), at<Il2CppString*>(o, kFsiName)) ||
                at<int32_t>(t, kFsiDataInit) != at<int32_t>(o, kFsiDataInit))
                return false;
            auto* a = (WIN32_FILE_ATTRIBUTE_DATA*)((uint8_t*)t + kFsiData);
            auto* b = (WIN32_FILE_ATTRIBUTE_DATA*)((uint8_t*)o + kFsiData);
            if (a->dwFileAttributes != b->dwFileAttributes || a->nFileSizeHigh != b->nFileSizeHigh || a->nFileSizeLow != b->nFileSizeLow ||
                memcmp(&a->ftLastWriteTime, &b->ftLastWriteTime, sizeof(FILETIME)) || memcmp(&a->ftCreationTime, &b->ftCreationTime, sizeof(FILETIME)))
                return false;
        }
        return i == ours->max_length;
    } catch (...) {
        return false;
    }
}

static Il2CppObject* hk_DirInfoEnumerateFiles(Il2CppObject* self, void* mi) {
    Snapshot* sn = (g_dirListOff || !self || !il2cpp.object_new) ? nullptr : my_snap();
    if (!sn) return orig_DirInfoEnumerateFiles(self, mi);
    if (!g_fileInfoClass) g_fileInfoClass = p_class_from_name(p_get_corlib(), "System.IO", "FileInfo");
    if (!g_stringClass) g_stringClass = p_class_from_name(p_get_corlib(), "System", "String");
    Il2CppString* full = at<Il2CppString*>(self, kFsiFullPath);
    if (!g_fileInfoClass || !g_stringClass || !full || full->length <= 0) return orig_DirInfoEnumerateFiles(self, mi);
    auto d = sn->dirs.find(dir_key(full->chars, (size_t)full->length));
    if (d == sn->dirs.end() || !d->second.ok) return orig_DirInfoEnumerateFiles(self, mi);
    size_t n = 0;
    for (const SnapEnt& e : d->second.ents) if (!(e.data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) n++;
    Il2CppArray* arr = p_array_new(g_fileInfoClass, n);
    if (!arr) return orig_DirInfoEnumerateFiles(self, mi);
    // Path.Join(the folder's full path without a trailing separator, name)
    std::u16string dir(full->chars, (size_t)full->length);
    while (dir.size() > 3 && (dir.back() == u'\\' || dir.back() == u'/')) dir.pop_back();
    bool sep = dir.back() == u'\\' || dir.back() == u'/';
    auto ctor = (void (*)(Il2CppObject*, Il2CppString*, Il2CppString*, Il2CppString*, bool, void*))(g_base + RVA_FileInfoCtorInternal);
    auto** slots = (void**)((uint8_t*)arr + kArrayData);
    size_t i = 0;
    for (const SnapEnt& e : d->second.ents) {
        if (e.data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::u16string p = dir;
        if (!sep) p += u'\\';
        p += e.name;
        Il2CppString* ps = p_string_new_utf16(p.data(), (int32_t)p.size());
        Il2CppString* ns = p_string_new_utf16(e.name.data(), (int32_t)e.name.size());
        Il2CppObject* fi = il2cpp.object_new(g_fileInfoClass);
        if (!ps || !ns || !fi) return orig_DirInfoEnumerateFiles(self, mi);
        ctor(fi, ps, nullptr, ns, true, nullptr);
        *(WIN32_FILE_ATTRIBUTE_DATA*)((uint8_t*)fi + kFsiData) = e.data;
        *(int32_t*)((uint8_t*)fi + kFsiDataInit) = 0;
        p_wbarrier_arr(arr, &slots[i++], fi);
    }
    if (g_dirListChecked.load() < kListChecks) {
        g_dirListChecked++;
        if (!dir_listing_matches(self, arr)) {
            g_dirListOff = true;
            logf("FileInfo listing self-check FAILED; the game lists folders itself from now on");
            return orig_DirInfoEnumerateFiles(self, mi);
        }
        if (g_dirListChecked.load() == kListChecks) logf("FileInfo listing self-check passed (%d folders)", kListChecks);
    }
    g_dirListHits++;
    return (Il2CppObject*)arr;
}

static Il2CppObject* hk_EnumerateFiles(Il2CppString* path, void* mi) {
    // From the snapshot when there is one (the same check as the prefetch listings below applies).
    if (Snapshot* sn = (!g_listOff && g_stringClass && t_inScanLoop && path && path->length > 0) ? my_snap() : nullptr) {
        auto it = sn->dirs.find(dir_key(path->chars, (size_t)path->length));
        if (it != sn->dirs.end() && it->second.ok) {
            std::vector<std::u16string> names;
            for (const SnapEnt& e : it->second.ents)
                if (!(e.data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.push_back(e.name);
            if (Il2CppArray* arr = make_path_array(path, names)) {
                bool ok = true;
                if (g_listChecked.load() < kListChecks) {
                    g_listChecked++;
                    std::vector<std::u16string> theirs;
                    ok = game_listing(path, theirs) && theirs.size() == names.size();
                    auto** slots = (Il2CppString**)((uint8_t*)arr + kArrayData);
                    for (size_t i = 0; ok && i < theirs.size(); i++)
                        ok = theirs[i].size() == (size_t)slots[i]->length && memcmp(theirs[i].data(), slots[i]->chars, theirs[i].size() * 2) == 0;
                    if (!ok) { g_listOff = true; logf("folder listing self-check FAILED; the game lists folders itself from now on"); return orig_EnumerateFiles(path, mi); }
                    if (g_listChecked.load() == kListChecks) logf("folder listing self-check passed (%d folders)", kListChecks);
                }
                g_snapListHits++;
                return (Il2CppObject*)arr;
            }
        }
    }
    Prefetch* p = g_pf.load(std::memory_order_acquire);
    if (!p || !t_inScanLoop || g_listOff || !g_stringClass || !path || path->length <= 0) return orig_EnumerateFiles(path, mi);
    Prefetch::Listing listing;
    {
        std::lock_guard<std::mutex> lk(p->mu);
        auto it = p->listings.find(pf_key(path->chars, (size_t)path->length));
        if (it == p->listings.end()) { p->listMiss++; return orig_EnumerateFiles(path, mi); }
        listing = std::move(it->second);
        p->listings.erase(it);
        if (listing.idx > p->consumer) p->consumer = listing.idx;
    }
    p->cv.notify_all();
    Il2CppArray* arr = make_path_array(path, listing.names);
    if (!arr) return orig_EnumerateFiles(path, mi);
    if (g_listChecked.load() < kListChecks) {
        g_listChecked++;
        std::vector<std::u16string> theirs;
        bool same = game_listing(path, theirs) && theirs.size() == listing.names.size();
        auto** slots = (Il2CppString**)((uint8_t*)arr + kArrayData);
        for (size_t i = 0; same && i < theirs.size(); i++)
            same = theirs[i].size() == (size_t)slots[i]->length && memcmp(theirs[i].data(), slots[i]->chars, theirs[i].size() * 2) == 0;
        if (!same) {
            g_listOff = true;
            logf("folder listing self-check FAILED (%zu vs %zu files); the game lists folders itself from now on", listing.names.size(), theirs.size());
            return orig_EnumerateFiles(path, mi);
        }
        if (g_listChecked.load() == kListChecks) logf("folder listing self-check passed (%d folders)", kListChecks);
    }
    p->listServed++;
    return (Il2CppObject*)arr;
}
