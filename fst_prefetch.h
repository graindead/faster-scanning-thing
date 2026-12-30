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

#include "fst_remember.h"

struct PfFile {
    int idx = 0;
    bool chart = false;
    bool mid = false;       // notes.mid (else notes.chart)
    bool scanned = false;   // scan holds midscan/chartscan's answer for data
    bool remembered = false;  // data is what fst_remember.h keeps of the file
    std::vector<uint8_t> data;
    uint8_t md5[16];
    midscan::Result scan;
};
// One song folder of the read-ahead. Everything here is guarded by Prefetch::mu, except that the
// worker reading the folder uses `names` on its own.
struct PfSlot {
    enum State : uint8_t { kWaiting, kReading, kDone, kPassed } state = kWaiting;
    bool listed = false;                          // `names` was filled from the snapshot
    std::vector<std::u16string> names;            // listed: the files to read; else (once done) all files, in the OS's order
    std::vector<std::pair<std::u16string, std::unique_ptr<PfFile>>> files;  // lower-case name -> what was read
    struct Mem { const MemRec* rec; bool served; };
    std::vector<Mem> mem;                         // files that needn't be read (fixed once the workers start, but for `served`)
    struct Learn { uint64_t key; WIN32_FILE_ATTRIBUTE_DATA data; const MemRec* expect; };
    std::vector<Learn> learn;                     // for each of `names` (listed): to remember it, or to check what is remembered
};
struct Prefetch {
    std::vector<std::u16string> folders;
    std::unordered_map<std::u16string, int> index;  // dir_key of a folder -> its place in folders (fixed once the workers start)
    std::vector<PfSlot> slots;
    std::mutex mu;
    std::condition_variable cv;      // workers: there may be a folder to read
    std::condition_variable cvDone;  // the scan: the folder it is waiting for has been read
    std::unique_ptr<MemStore> mem;   // what earlier scans read
    std::vector<MemNew> learned;     // and what this one did
    size_t remembered = 0, checked = 0;
    uint64_t memText = 0, memCharts = 0;
    std::vector<std::vector<uint8_t>> spare;  // used chart buffers, for the workers to fill again
    size_t bytes = 0;
    int consumer = -1;   // highest folder index the game has asked about
    int next = 0;        // next folder index to read
    int swept = 0;       // folders before this one have been cleared
    int wokenAt = -1;    // consumer when the workers were last woken
    int idle = 0;        // workers waiting on cv
    int wanted = -1;     // folder the scan is waiting for
    int active = 0;      // workers reading a folder now
    int allowed = 2;     // how many may (pf_pace)
    int mostActive = 0;
    bool fast = false;   // fast_scans
    ULONGLONG pacedAt = 0, cpuIdle = 0, cpuAll = 0;  // for pf_pace
    double busySum = 0; int busyCount = 0;
    bool stop = false;
    std::vector<std::thread> ths;
    uint64_t waits = 0;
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
static constexpr int kAheadFolders = 768;
static constexpr int kWakeEvery = 16;  // folders the scan moves on before idle workers are woken
static constexpr size_t kMaxBytes = 512u << 20;

// Lower-case path with backslashes, for lookups. Plain ASCII (nearly every path) is done here;
// Windows only lower-cases the rest.
static void pf_key_into(std::u16string& k, const char16_t* s, size_t n) {
    k.resize(n);
    char16_t seen = 0;
    for (size_t i = 0; i < n; i++) {
        char16_t c = s[i];
        seen |= c;
        k[i] = c == u'/' ? u'\\' : c >= u'A' && c <= u'Z' ? (char16_t)(c + 32) : c;
    }
    if (seen >= 128) CharLowerBuffW((LPWSTR)k.data(), (DWORD)n);
}

static std::u16string pf_key(const char16_t* s, size_t n) {
    std::u16string k;
    pf_key_into(k, s, n);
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

static bool pf_wanted_name(const std::u16string& key) { return key == u"song.ini" || key == u"notes.mid" || key == u"notes.chart"; }

// Reads one file of folder i (and, for a chart, hashes it and runs the chart reader).
static std::unique_ptr<PfFile> pf_read(const std::u16string& folder, const std::u16string& name, const std::u16string& key, int i, std::vector<uint8_t>&& buf) {
    auto f = std::make_unique<PfFile>();
    f->idx = i;
    f->mid = key == u"notes.mid";
    f->chart = f->mid || key == u"notes.chart";
    if (f->chart) f->data = std::move(buf);
    if (!read_whole(folder + u"\\" + name, f->data)) return nullptr;
    if (f->chart) {
        if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, f->data.data(), (ULONG)f->data.size(), f->md5, 16) != 0) return nullptr;
        f->scan = f->mid ? midscan::scan(f->data.data(), f->data.size()) : chartscan::scan(f->data.data(), f->data.size());
        f->scanned = true;
    }
    return f;
}

// A file that has just been read: remembers it, or compares it with what was remembered.
static void pf_learn(const PfSlot::Learn& l, const PfFile& f, std::vector<MemNew>& learned) {
    MemNew n;
    bool made = mem_make(n, l.key, !f.chart ? kMemIni : f.mid ? kMemMid : kMemChart, l.data, f.data, f.chart ? f.md5 : nullptr, f.chart ? &f.scan : nullptr);
    if (!l.expect) { if (made) learned.push_back(std::move(n)); return; }
    if (f.data.size() != l.data.nFileSizeLow) return;  // changed since the scan listed it
    const MemRec& e = *l.expect;
    bool same = made && e.kind == n.rec.kind && e.flags == n.rec.flags && e.len == n.rec.len && memcmp(e.md5, n.rec.md5, 16) == 0 && memcmp(e.diffs, n.rec.diffs, 16) == 0;
    if (!same && !g_memBad.exchange(true)) logf("remembered files: one wasn't as remembered; every file is read from now on");
}

// Lists a folder the snapshot doesn't have. False if the listing was cut short.
static bool pf_list(const std::u16string& folder, std::vector<std::u16string>& names) {
    std::u16string pattern = folder + u"\\*";
    WIN32_FIND_DATAW fd;
    HANDLE fh = FindFirstFileExW((LPCWSTR)pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (fh == INVALID_HANDLE_VALUE) return false;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.emplace_back((const char16_t*)fd.cFileName);
    } while (FindNextFileW(fh, &fd));
    bool all = GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(fh);
    return all;
}

// Keeps the whole PC at about half busy or less while the scan reads ahead. Opening a file that
// isn't in memory makes the virus scanner check it, which keeps about one core busy per worker, at
// the scanner's own priority: a thread per core would leave nothing for other programs (a stream,
// say). So the number of workers follows how busy the PC is, whoever is using it. Call with p->mu held.
// fast_scans=1 in FST.ini turns the limit off: up to 16 workers read all the time.
static bool fast_scans();
static constexpr double kBusyMore = 0.40, kBusyLess = 0.50;
static void pf_pace(Prefetch* p) {
    ULONGLONG now = GetTickCount64();
    if (now - p->pacedAt < 100) return;
    FILETIME fi, fk, fu;
    if (!GetSystemTimes(&fi, &fk, &fu)) return;
    auto t = [](const FILETIME& f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; };
    ULONGLONG idle = t(fi), all = t(fk) + t(fu);  // kernel time includes idle time
    if (p->pacedAt && all > p->cpuAll) {
        double busy = 1.0 - std::min(1.0, (double)(idle - p->cpuIdle) / (double)(all - p->cpuAll));
        p->busySum += busy;
        p->busyCount++;
        if (p->fast) {}
        else if (busy > kBusyLess) p->allowed = std::max(1, busy > 0.7 ? p->allowed / 2 : p->allowed - 1);
        else if (busy < kBusyMore && p->allowed < (int)p->ths.size() && p->active + 1 >= p->allowed) { p->allowed++; p->cv.notify_one(); }
    }
    p->pacedAt = now;
    p->cpuIdle = idle;
    p->cpuAll = all;
}

static void pf_worker(Prefetch* p) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);  // the scan itself comes first on a busy PC
    for (;;) {
        int i;
        std::vector<uint8_t> buf;
        {
            std::unique_lock<std::mutex> lk(p->mu);
            for (;;) {
                if (p->stop) return;
                pf_pace(p);
                if (p->next <= p->consumer) p->next = p->consumer + 1;  // the scan got ahead: don't read what it has passed
                if (p->next >= (int)p->slots.size()) return;
                if (p->active < p->allowed && p->next <= p->consumer + kAheadFolders && p->bytes < kMaxBytes) break;
                p->idle++;
                p->cv.wait(lk);
                p->idle--;
            }
            i = p->next++;
            p->mostActive = std::max(p->mostActive, ++p->active);
            p->slots[i].state = PfSlot::kReading;
            if (!p->spare.empty()) { buf = std::move(p->spare.back()); p->spare.pop_back(); }
        }
        const std::u16string& folder = p->folders[i];
        PfSlot& slot = p->slots[i];
        std::vector<std::u16string> listing;
        std::vector<std::pair<std::u16string, std::unique_ptr<PfFile>>> files;
        std::vector<MemNew> learned;
        bool listed = slot.listed;
        size_t bytes = 0;
        if (listed || (!ends_with_i(folder, u".sng") && !ends_with_i(folder, u".srb"))) {
            bool whole = listed || pf_list(folder, listing);
            const std::vector<std::u16string>& names = listed ? slot.names : listing;
            for (size_t j = 0; j < names.size(); j++) {
                const std::u16string& name = names[j];
                std::u16string key = pf_key(name.data(), name.size());
                if (!pf_wanted_name(key)) continue;
                if (auto f = pf_read(folder, name, key, i, std::move(buf))) {
                    bytes += f->data.size();
                    if (j < slot.learn.size()) pf_learn(slot.learn[j], *f, learned);
                    files.emplace_back(std::move(key), std::move(f));
                }
            }
            if (!whole) listing.clear();  // listing cut short: let the game list it
        }
        bool wake;
        {
            std::lock_guard<std::mutex> lk(p->mu);
            p->active--;
            std::move(learned.begin(), learned.end(), std::back_inserter(p->learned));
            if (!listed) slot.names = std::move(listing);
            if (i >= p->consumer - 2) { slot.files = std::move(files); p->bytes += bytes; slot.state = PfSlot::kDone; }
            else slot.state = PfSlot::kPassed;
            wake = p->wanted == i;
        }
        if (wake) p->cvDone.notify_one();
    }
}

// The scan has reached folder i. Clears folders it has passed and wakes idle workers now and then. Call with p->mu held.
static bool pf_reached(Prefetch* p, int i) {
    if (i > p->consumer) p->consumer = i;
    bool wasFull = p->bytes >= kMaxBytes;
    for (; p->swept < p->consumer - 2; p->swept++) {
        PfSlot& s = p->slots[p->swept];
        for (auto& f : s.files) p->bytes -= f.second->data.size();
        s.files.clear();
        if (s.state == PfSlot::kDone) s.state = PfSlot::kPassed;
    }
    if (!p->idle || (p->consumer - p->wokenAt < kWakeEvery && !wasFull)) return false;
    p->wokenAt = p->consumer;
    return true;
}

static const char16_t* const kMemNames[] = {u"song.ini", u"notes.mid", u"notes.chart"};  // by MemRec::kind

// song.ini or the start of a .chart, from memory; once, since the game may write to song.ini and read it again.
static std::unique_ptr<PfFile> pf_from_mem(const MemStore& m, PfSlot& slot, std::u16string_view name, int i) {
    for (PfSlot::Mem& e : slot.mem) {
        if (e.served || e.rec->kind == kMemMid || name != kMemNames[e.rec->kind]) continue;
        e.served = true;
        auto f = std::make_unique<PfFile>();
        f->idx = i;
        f->remembered = true;
        f->chart = e.rec->kind == kMemChart;
        f->data.assign(m.text.data() + e.rec->at, m.text.data() + e.rec->at + e.rec->len);
        return f;
    }
    return nullptr;
}

// What is remembered of this chart, if it needn't be read.
static const MemRec* pf_mem_chart(Prefetch* p, Il2CppString* path, bool mid) {
    if (!p->mem || g_memBad) return nullptr;
    static thread_local std::u16string key;
    pf_key_into(key, path->chars, (size_t)path->length);
    size_t slash = key.rfind(u'\\');
    if (slash == std::u16string::npos) return nullptr;
    auto it = p->index.find(key.substr(0, slash));
    if (it == p->index.end()) return nullptr;
    for (const PfSlot::Mem& e : p->slots[it->second].mem)
        if (e.rec->kind == (mid ? kMemMid : kMemChart) && key.compare(slash + 1, std::u16string::npos, kMemNames[e.rec->kind]) == 0) return e.rec;
    return nullptr;
}

// Hand out a prefetched file once (removes it). Only the scan's thread calls this.
static std::unique_ptr<PfFile> pf_take(Prefetch* p, Il2CppString* path) {
    if (!path || path->length <= 0) return nullptr;
    static thread_local std::u16string key, dir;
    pf_key_into(key, path->chars, (size_t)path->length);
    size_t slash = key.rfind(u'\\');
    if (slash == std::u16string::npos) { p->misses++; return nullptr; }
    dir.assign(key, 0, slash);
    auto it = p->index.find(dir);
    if (it == p->index.end()) { p->misses++; return nullptr; }
    std::unique_ptr<PfFile> f;
    bool wake;
    {
        std::unique_lock<std::mutex> lk(p->mu);
        PfSlot& slot = p->slots[it->second];
        wake = pf_reached(p, it->second);
        if (!slot.mem.empty() && !g_memBad) f = pf_from_mem(*p->mem, slot, std::u16string_view(key).substr(slash + 1), it->second);
        if (f) { lk.unlock(); if (wake) p->cv.notify_all(); return f; }
        if (slot.state == PfSlot::kReading) {  // a worker is on it: waiting is quicker than reading it a second time
            p->waits++;
            p->wanted = it->second;
            p->cvDone.wait_for(lk, std::chrono::seconds(10), [&] { return slot.state != PfSlot::kReading; });
            p->wanted = -1;
        }
        if (slot.state == PfSlot::kDone)
            for (auto& e : slot.files)
                if (e.second && key.size() - slash - 1 == e.first.size() && key.compare(slash + 1, e.first.size(), e.first) == 0) {
                    f = std::move(e.second);
                    p->bytes -= f->data.size();
                    e = std::move(slot.files.back());
                    slot.files.pop_back();
                    break;
                }
    }
    if (wake) p->cv.notify_all();
    if (!f) p->misses++;
    return f;
}

// A chart the scan is done with: its buffer goes back to the workers.
static void pf_recycle(Prefetch* p, std::unique_ptr<PfFile> f) {
    if (!f || f->data.capacity() > (4u << 20)) return;
    std::lock_guard<std::mutex> lk(p->mu);
    if (p->spare.size() < 64) p->spare.push_back(std::move(f->data));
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

static size_t pf_fill_slots(Prefetch* p);
static void pf_remember(Prefetch* p);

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
    g_unchangedFolders.clear();
    if (library_folders(lib) && !lib.empty()) {
        g_unchangedFolders.reserve(lib.size());
        for (auto& f : lib) g_unchangedFolders.insert(dir_key(f.data(), f.size()));
        std::vector<std::u16string> rest;
        for (auto& f : p->folders) if (!g_unchangedFolders.count(dir_key(f.data(), f.size()))) rest.push_back(std::move(f));
        p->folders = std::move(rest);
    }
    if (!p->folders.empty()) p->mem = mem_load();
    size_t toRead = pf_fill_slots(p);
    if (!g_byteClass && p_get_corlib && p_class_from_name) g_byteClass = p_class_from_name(p_get_corlib(), "System", "Byte");
    if (!g_stringClass && p_get_corlib && p_class_from_name) g_stringClass = p_class_from_name(p_get_corlib(), "System", "String");
    // At most this many; pf_pace decides how many of them read at a time.
    p->fast = fast_scans();
    const unsigned cores = std::thread::hardware_concurrency();
    unsigned n = std::max(2u, p->fast ? std::min(16u, cores - cores / 4) : std::min(8u, cores / 2));
    if (p->fast) p->allowed = (int)n;
    n = std::min(n, (unsigned)(toRead ? toRead / 8 + 2 : 0));
    {
        std::lock_guard<std::mutex> lk(p->mu);  // the workers look at ths
        for (unsigned i = 0; i < n; i++) p->ths.emplace_back(pf_worker, p);
    }
    g_pf = p;
    logf("prefetch: started for %zu folders on %u threads (%zu already in the song cache)", p->folders.size(), n, all - p->folders.size());
    if (p->mem) logf("remembered files: %zu needn't be read again (and %zu are, to check)", p->remembered, p->checked);
}

static void pf_stop() {
    Prefetch* p = g_pf.exchange(nullptr);
    if (!p) return;
    { std::lock_guard<std::mutex> lk(p->mu); p->stop = true; }
    p->cv.notify_all();
    for (auto& t : p->ths) t.join();
    t_lastChart.reset();
    logf("prefetch: song.ini served %llu, charts served %llu, MD5 reused %llu, not prefetched %llu, waited for %llu; folder listings served %llu, listed by the game %llu",
         (unsigned long long)p->textHits, (unsigned long long)p->bytesHits, (unsigned long long)p->md5Hits,
         (unsigned long long)p->misses, (unsigned long long)p->waits, (unsigned long long)p->listServed, (unsigned long long)p->listMiss);
    if (p->mem) logf("remembered files: used for %llu song.ini and %llu charts", (unsigned long long)p->memText, (unsigned long long)p->memCharts);
    pf_remember(p);
    logf("prefetch: up to %d threads read at a time%s; the PC was %.0f%% busy on average", p->mostActive, p->fast ? " (fast_scans)" : "", p->busyCount ? 100 * p->busySum / p->busyCount : 0.0);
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
    if (f->remembered) p->memText++; else p->textHits++;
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
    if (f->remembered) { t_lastChart.reset(); return a; }  // only the start of the chart: never to be taken for it
    p->bytesHits++;
    if (f->chart) { std::swap(t_lastChart, f); pf_recycle(p, std::move(f)); }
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

struct SnapEnt {
    std::u16string name, lower;  // lower: the lower-case name, empty if that is the same as name
    WIN32_FILE_ATTRIBUTE_DATA data;
    bool is_dir() const { return (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0; }
    const std::u16string& key() const { return lower.empty() ? name : lower; }
};
struct SnapDir {
    std::vector<SnapEnt> ents;       // in the OS's order
    std::vector<uint32_t> byKey;     // big folders only: ents ordered by key
    bool ok = false;
    static constexpr size_t kIndexFrom = 32;
    void index() {
        if (ents.size() < kIndexFrom) return;
        byKey.resize(ents.size());
        for (size_t i = 0; i < ents.size(); i++) byKey[i] = (uint32_t)i;
        std::stable_sort(byKey.begin(), byKey.end(), [&](uint32_t a, uint32_t b) { return ents[a].key() < ents[b].key(); });
    }
    const SnapEnt* find(std::u16string_view k) const {
        if (byKey.empty()) {
            for (const SnapEnt& e : ents) if (e.key() == k) return &e;
            return nullptr;
        }
        auto it = std::lower_bound(byKey.begin(), byKey.end(), k, [&](uint32_t a, std::u16string_view v) { return std::u16string_view(ents[a].key()) < v; });
        return it != byKey.end() && ents[*it].key() == k ? &ents[*it] : nullptr;
    }
};
// The listed folders. Files are found through their folder, and the last folder is remembered:
// the game asks about a song's folder, song.ini and chart one after another. One thread at a time.
struct SnapTree {
    std::unordered_map<std::u16string, SnapDir> dirs;  // dir_key of the folder path
    std::u16string lastKey;
    const SnapDir* last = nullptr;
    const SnapDir* dir(std::u16string_view k) {
        if (last && lastKey == k) return last;
        lastKey.assign(k);
        auto it = dirs.find(lastKey);
        last = it == dirs.end() ? nullptr : &it->second;
        return last;
    }
    const SnapEnt* entry(std::u16string_view k) {  // a file or folder, as its parent folder lists it
        size_t slash = k.rfind(u'\\');
        if (slash == std::u16string_view::npos) return nullptr;
        const SnapDir* d = dir(k.substr(0, slash));
        return d ? d->find(k.substr(slash + 1)) : nullptr;
    }
};
struct Snapshot {
    SnapTree tree;
    size_t nfiles = 0;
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

// Set on a thread's behalf while it loads the cache, scans or writes the cache: the menu code
// must not clear the snapshot then, however long ago it was last used (a PC that slept mid-scan).
static std::atomic<int> g_snapBusy{0};
struct SnapBusy { SnapBusy() { g_snapBusy++; } ~SnapBusy() { g_snapBusy--; } };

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
    SnapTree tree;                                                         // the snapshot's listings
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
    h->tree = std::move(sn->tree);
    h->tree.last = sn->tree.last = nullptr;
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
// The snapshot (listing every song folder) takes a moment on a big library,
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

static void dir_key_into(std::u16string& k, const char16_t* s, size_t n) {
    while (n > 3 && (s[n - 1] == u'\\' || s[n - 1] == u'/')) n--;
    pf_key_into(k, s, n);
}

static std::u16string dir_key(const char16_t* s, size_t n) {
    std::u16string k;
    dir_key_into(k, s, n);
    return k;
}

// Where each read-ahead folder is and, from the snapshot, which of its files to read. Returns how many folders have any.
static size_t pf_fill_slots(Prefetch* p) {
    size_t toRead = 0;
    const uint64_t turn = GetTickCount64() / 1000;  // which ones are checked differs from scan to scan
    p->slots = std::vector<PfSlot>(p->folders.size());
    p->index.reserve(p->folders.size());
    Snapshot* sn = g_snap.load(std::memory_order_acquire);
    if (sn && sn->thread != GetCurrentThreadId()) sn = nullptr;
    std::u16string key;
    for (size_t i = 0; i < p->folders.size(); i++) {
        dir_key_into(key, p->folders[i].data(), p->folders[i].size());
        const SnapDir* d = sn ? sn->tree.dir(key) : nullptr;
        if (d && d->ok) {
            p->slots[i].listed = true;
            PfSlot& slot = p->slots[i];
            for (const SnapEnt& e : d->ents) {
                if (e.is_dir() || !pf_wanted_name(e.key())) continue;
                const uint64_t k = mem_key(key + u"\\" + e.key());
                const MemRec* r = p->mem ? p->mem->find(k) : nullptr;
                if (r && !mem_same_file(*r, e.data)) r = nullptr;
                const bool check = r && (r->key + turn) % kMemCheck == 0;
                if (r && !check) { slot.mem.push_back({r, false}); p->remembered++; continue; }
                p->checked += check;
                slot.names.push_back(e.name);
                slot.learn.push_back({k, e.data, r});
            }
        }
        toRead += !p->slots[i].listed || !p->slots[i].names.empty();
        p->index.emplace(key, (int)i);
    }
    return toRead;
}

// The scan is over: saves what it read, if anything, and drops files that are gone.
static void pf_remember(Prefetch* p) {
    if (!g_memEnabled || !g_memPath[0] || !mem_packer().ready() || (p->learned.empty() && !g_memBad)) return;
    std::unique_ptr<std::vector<uint64_t>> alive;
    Snapshot* sn = g_snap.load(std::memory_order_acquire);
    if (sn && sn->thread == GetCurrentThreadId() && sn->complete) {
        alive = std::make_unique<std::vector<uint64_t>>();
        for (const auto& d : sn->tree.dirs)
            for (const SnapEnt& e : d.second.ents)
                if (!e.is_dir() && pf_wanted_name(e.key())) alive->push_back(mem_key(d.first + u"\\" + e.key()));
        std::sort(alive->begin(), alive->end());
    }
    mem_save(std::move(p->mem), std::move(p->learned), std::move(alive));
}

// Lists one folder; its subfolders are added to `subs`. Returns the error if it couldn't be listed whole.
static DWORD snap_list(const std::u16string& dir, SnapDir& sd, std::vector<std::u16string>& subs) {
    // \\?\ form, so folders past MAX_PATH can be listed too (the game's own code handles those)
    std::u16string pattern = dir + u"\\*";
    for (auto& c : pattern) if (c == u'/') c = u'\\';
    if (pattern.size() > 2 && pattern[1] == u':') pattern.insert(0, u"\\\\?\\");
    else if (pattern.compare(0, 2, u"\\\\") == 0 && pattern.compare(0, 4, u"\\\\?\\") != 0) pattern.replace(0, 2, u"\\\\?\\UNC\\");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((LPCWSTR)pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    do {
        const char16_t* nm = (const char16_t*)fd.cFileName;
        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (isDir && nm[0] == u'.' && (nm[1] == 0 || (nm[1] == u'.' && nm[2] == 0))) continue;
        SnapEnt& e = sd.ents.emplace_back();
        e.name = nm;
        pf_key_into(e.lower, e.name.data(), e.name.size());
        if (e.lower == e.name) e.lower.clear();
        e.data.dwFileAttributes = fd.dwFileAttributes;
        e.data.ftCreationTime = fd.ftCreationTime;
        e.data.ftLastAccessTime = fd.ftLastAccessTime;
        e.data.ftLastWriteTime = fd.ftLastWriteTime;
        e.data.nFileSizeHigh = fd.nFileSizeHigh;
        e.data.nFileSizeLow = fd.nFileSizeLow;
        if (isDir) subs.push_back(dir + u"\\" + e.name);
    } while (FindNextFileW(h, &fd));
    DWORD err = GetLastError();
    FindClose(h);
    sd.ok = err == ERROR_NO_MORE_FILES;
    sd.index();
    return sd.ok ? 0 : err;
}

static Snapshot* take_snapshot(const std::vector<std::u16string>& roots) {
    auto* sn = new Snapshot();
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::u16string> q;     // folders any thread may take
    std::atomic<unsigned> waiting{0};  // threads with nothing to do (changed with mu held)
    std::atomic<size_t> ndirs{0}, nfound{0};
    std::atomic<bool> abort{false};
    bool done = false;
    for (const auto& r : roots) {
        size_t n = r.size();
        while (n > 3 && (r[n - 1] == u'\\' || r[n - 1] == u'/')) n--;
        q.emplace_back(r.substr(0, n));
    }
    const unsigned n = std::max(2u, std::min(8u, std::thread::hardware_concurrency() / 2));
    std::vector<std::vector<std::pair<std::u16string, SnapDir>>> found(n);
    // Each thread works through the folders it finds itself and only shares when another has run dry.
    auto worker = [&](unsigned me) {
        std::deque<std::u16string> mine;  // oldest first, so a link loop is met near the top, not followed to the bottom
        std::vector<std::u16string> subs;
        size_t files = 0;
        while (!abort) {
            if (mine.empty()) {
                std::unique_lock<std::mutex> lk(mu);
                if (++waiting == n && q.empty()) { done = true; cv.notify_all(); }
                cv.wait(lk, [&] { return done || abort || !q.empty(); });
                if (q.empty() || abort) break;
                waiting--;
                size_t take = std::max<size_t>(1, q.size() / n);
                for (; take; take--) { mine.push_back(std::move(q.back())); q.pop_back(); }
            }
            std::u16string dir = std::move(mine.front());
            mine.pop_front();
            SnapDir sd;
            subs.clear();
            DWORD err = snap_list(dir, sd, subs);
            size_t known = nfound += subs.size();
            std::move(subs.begin(), subs.end(), std::back_inserter(mine));
            if (err) {
                std::lock_guard<std::mutex> lk(mu);
                sn->complete = false;
                if (sn->failed.size() < 5) sn->failed.emplace_back(dir, err);
            }
            for (const SnapEnt& e : sd.ents) files += !e.is_dir();
            found[me].emplace_back(dir_key(dir.data(), dir.size()), std::move(sd));
            ndirs++;
            if (known > 2000000) { std::lock_guard<std::mutex> lk(mu); abort = true; cv.notify_all(); }  // a link loop, most likely
            if (waiting && mine.size() > 1) {
                std::lock_guard<std::mutex> lk(mu);
                size_t give = mine.size() / 2;  // the oldest ones: usually the biggest branches
                q.insert(q.end(), std::make_move_iterator(mine.begin()), std::make_move_iterator(mine.begin() + give));
                mine.erase(mine.begin(), mine.begin() + give);
                cv.notify_all();
            }
        }
        std::lock_guard<std::mutex> lk(mu);
        sn->nfiles += files;
    };
    std::vector<std::thread> ths;
    for (unsigned i = 0; i < n; i++) ths.emplace_back(worker, i);
    for (auto& t : ths) t.join();
    if (abort) { delete sn; return nullptr; }
    sn->tree.dirs.reserve(ndirs);
    for (auto& v : found)
        for (auto& d : v) sn->tree.dirs.emplace(std::move(d.first), std::move(d.second));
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
    logf("songs snapshot: %zu folders, %zu files in %.2f s%s", sn->tree.dirs.size(), sn->nfiles,
         (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart, sn->complete ? "" : " (some folders couldn't be listed)");
    for (auto& fl : sn->failed) {
        std::string u8;
        for (char16_t c : fl.first) u8 += c < 128 ? (char)c : '?';
        logf("  couldn't list %s (error %lu)", u8.c_str(), fl.second);
    }
    delete g_snap.exchange(sn);
    return sn;
}

static void same_loaded(Il2CppObject* scanner);

static void hk_CacheLoad(Il2CppObject* self, bool arg, void* mi) {
    SnapBusy busy;
    snap_free();
    t_snapWanted = g_snapEnabled;  // a scan may follow; the snapshot is taken when first needed
    t_preSnapChecks = 0;
    uint64_t h0 = g_snapAttrHits, d0 = g_dirListHits;
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    struct Guard { ~Guard() { t_inCacheLoad = false; } } guard;
    t_inCacheLoad = true;
    orig_CacheLoad(self, arg, mi);
    same_loaded(self);
    QueryPerformanceCounter(&t1);
    logf("song cache load (%d): %.2f s, file and folder checks answered from the snapshot %llu, folder listings %llu", (int)arg,
         (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart, (unsigned long long)(g_snapAttrHits - h0),
         (unsigned long long)(g_dirListHits - d0));
}

// Called from the menu code: a snapshot nobody has used for a minute isn't needed any more, nor
// are the times kept for a cache write that never came (a cancelled scan).
static void snap_expire() {
    if (g_snapBusy) return;
    WriteHint* hint = g_writeHint.load(std::memory_order_acquire);
    if (hint && GetTickCount64() - hint->at > 60000) delete g_writeHint.exchange(nullptr);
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
    static thread_local std::u16string key;
    dir_key_into(key, path->chars, (size_t)path->length);
    const SnapEnt* ent = sn->tree.entry(key);
    if (!ent) return false;
    if (ent->is_dir()) {
        // Folders: only while the cache is loading, which only asks whether each song folder
        // exists (a folder's times as listed by its parent can lag behind, so they aren't trusted).
        if (!t_inCacheLoad || g_snapDirOff) return false;
        if (g_snapDirChecked.load() < kSnapAttrChecks) {
            g_snapDirChecked++;
            WIN32_FILE_ATTRIBUTE_DATA real;
            std::u16string p = os_path(std::u16string(path->chars, (size_t)path->length));
            if (!GetFileAttributesExW((LPCWSTR)p.c_str(), GetFileExInfoStandard, &real) || real.dwFileAttributes != ent->data.dwFileAttributes) {
                g_snapDirOff = true;
                logf("snapshot folder-check self-check FAILED; the game checks folders itself from now on");
                return false;
            }
            if (g_snapDirChecked.load() == kSnapAttrChecks) logf("snapshot folder-check self-check passed (%d folders)", kSnapAttrChecks);
        }
        *data = ent->data;
        g_snapAttrHits++;
        return true;
    }
    if (g_snapAttrChecked.load() < kSnapAttrChecks) {
        g_snapAttrChecked++;
        std::u16string p = os_path(std::u16string(path->chars, (size_t)path->length));
        WIN32_FILE_ATTRIBUTE_DATA real;
        const WIN32_FILE_ATTRIBUTE_DATA& m = ent->data;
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
    *data = ent->data;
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
    static thread_local std::u16string key;
    dir_key_into(key, path->chars, (size_t)path->length);
    const SnapEnt* ent = sn->tree.entry(key);
    if (!ent) return orig_FileGetAttributes(path, mi);
    DWORD attrs = ent->data.dwFileAttributes;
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
        static thread_local std::u16string key;
        dir_key_into(key, s->p, n);
        const SnapEnt* ent = nullptr;
        if (sn->tree.dir(key) || ((ent = sn->tree.entry(key)) != nullptr && ent->is_dir())) {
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
    if (!sn->tree.dir(rootKey)) return orig_EnumerateFiles3(path, pattern, opts, mi);
    // Same order as the game's enumerator: breadth-first, each folder's entries in OS order;
    // entries with a skipped attribute are neither returned nor descended into.
    std::u16string base(path->chars, (size_t)path->length);
    char16_t last = base.back();
    if (last != u'\\' && last != u'/') base += u'\\';
    struct Step { const SnapDir* dir; std::u16string key, path; };  // path: with a separator at the end
    std::vector<Step> steps;
    steps.push_back({sn->tree.dir(rootKey), rootKey, base});
    size_t total = 0;
    for (size_t i = 0; i < steps.size(); i++) {
        if (!steps[i].dir || !steps[i].dir->ok) return orig_EnumerateFiles3(path, pattern, opts, mi);
        const SnapDir& d = *steps[i].dir;
        for (const SnapEnt& e : d.ents) {
            if (skip & e.data.dwFileAttributes) continue;
            if (!e.is_dir()) { total++; continue; }
            std::u16string key = steps[i].key;
            if (key.back() != u'\\') key += u'\\';
            key += e.key();
            const SnapDir* sub = sn->tree.dir(key);
            steps.push_back({sub, std::move(key), steps[i].path + e.name + u"\\"});
        }
    }
    auto each_file = [&](auto&& fn) {
        std::u16string full;
        for (const Step& st : steps)
            for (const SnapEnt& e : st.dir->ents) {
                if ((skip & e.data.dwFileAttributes) || e.is_dir()) continue;
                full.assign(st.path);
                full += e.name;
                if (!fn(full)) return false;
            }
        return true;
    };
    // Each Songs folder is checked the first time it's walked in a session (an empty result is
    // returned but checked again next time).
    static std::mutex verifiedMu;
    static std::vector<std::u16string> verified;
    bool known;
    { std::lock_guard<std::mutex> lk(verifiedMu); known = std::find(verified.begin(), verified.end(), rootKey) != verified.end(); }
    if (!known && g_walkPassed && total) known = true;  // passed before with this FST version
    if (!known) {
        std::vector<std::u16string> theirs, out;
        out.reserve(total);
        each_file([&](const std::u16string& f) { out.push_back(f); return true; });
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
    Il2CppArray* arr = p_array_new(g_stringClass, total);
    if (!arr) return orig_EnumerateFiles3(path, pattern, opts, mi);
    auto** slots = (void**)((uint8_t*)arr + kArrayData);
    size_t at = 0;
    bool built = each_file([&](const std::u16string& f) {
        Il2CppString* str = p_string_new_utf16(f.data(), (int32_t)f.size());
        if (!str || at >= total) return false;
        p_wbarrier_arr(arr, &slots[at++], str);
        return true;
    });
    if (!built) return orig_EnumerateFiles3(path, pattern, opts, mi);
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

// The cache load only looks for files called video.something among them. Once the listings have passed
// their self-check it gets just the names that could be that, instead of an object for every file.
static bool maybe_video(const std::u16string& key) {
    static constexpr char16_t kVideo[] = u"video";
    if (key.size() < 5) return false;
    for (size_t i = 0; i < 5; i++) if (key[i] < 128 && key[i] != kVideo[i]) return false;
    return true;
}

static Il2CppObject* hk_DirInfoEnumerateFiles(Il2CppObject* self, void* mi) {
    Snapshot* sn = (g_dirListOff || !self || !il2cpp.object_new) ? nullptr : my_snap();
    if (!sn) return orig_DirInfoEnumerateFiles(self, mi);
    if (!g_fileInfoClass) g_fileInfoClass = p_class_from_name(p_get_corlib(), "System.IO", "FileInfo");
    if (!g_stringClass) g_stringClass = p_class_from_name(p_get_corlib(), "System", "String");
    Il2CppString* full = at<Il2CppString*>(self, kFsiFullPath);
    if (!g_fileInfoClass || !g_stringClass || !full || full->length <= 0) return orig_DirInfoEnumerateFiles(self, mi);
    static thread_local std::u16string key;
    dir_key_into(key, full->chars, (size_t)full->length);
    const SnapDir* d = sn->tree.dir(key);
    if (!d || !d->ok) return orig_DirInfoEnumerateFiles(self, mi);
    const bool videoOnly = t_inCacheLoad && g_dirListChecked.load() >= kListChecks;
    size_t n = 0;
    for (const SnapEnt& e : d->ents) if (!e.is_dir() && (!videoOnly || maybe_video(e.key()))) n++;
    Il2CppArray* arr = p_array_new(g_fileInfoClass, n);
    if (!arr) return orig_DirInfoEnumerateFiles(self, mi);
    // Path.Join(the folder's full path without a trailing separator, name)
    std::u16string dir(full->chars, (size_t)full->length);
    while (dir.size() > 3 && (dir.back() == u'\\' || dir.back() == u'/')) dir.pop_back();
    if (dir.back() != u'\\' && dir.back() != u'/') dir += u'\\';
    const size_t dirLen = dir.size();
    auto ctor = (void (*)(Il2CppObject*, Il2CppString*, Il2CppString*, Il2CppString*, bool, void*))(g_base + RVA_FileInfoCtorInternal);
    auto** slots = (void**)((uint8_t*)arr + kArrayData);
    size_t i = 0;
    for (const SnapEnt& e : d->ents) {
        if (e.is_dir() || (videoOnly && !maybe_video(e.key()))) continue;
        dir.resize(dirLen);
        dir += e.name;
        Il2CppString* ps = p_string_new_utf16(dir.data(), (int32_t)dir.size());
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
        static thread_local std::u16string key;
        dir_key_into(key, path->chars, (size_t)path->length);
        const SnapDir* d = sn->tree.dir(key);
        if (d && d->ok) {
            std::vector<std::u16string> names;
            names.reserve(d->ents.size());
            for (const SnapEnt& e : d->ents) if (!e.is_dir()) names.push_back(e.name);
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
    struct { std::vector<std::u16string> names; } listing;
    auto at = p->index.find(dir_key(path->chars, (size_t)path->length));
    if (at == p->index.end()) { p->listMiss++; return orig_EnumerateFiles(path, mi); }
    bool have = false, wake;
    {
        std::lock_guard<std::mutex> lk(p->mu);
        PfSlot& slot = p->slots[at->second];
        if (slot.state == PfSlot::kDone && !slot.listed && !slot.names.empty()) { listing.names = std::move(slot.names); slot.names.clear(); have = true; }
        wake = pf_reached(p, at->second);
    }
    if (wake) p->cv.notify_all();
    if (!have) { p->listMiss++; return orig_EnumerateFiles(path, mi); }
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
