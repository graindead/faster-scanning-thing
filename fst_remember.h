// fst_remember.h: part of fst.cpp, split out only to keep files small. It is included by
// fst_prefetch.h at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: remembering what earlier scans read from song files.

// ---------------------------------------------------------------- remembered files
// Opening a song file is what a scan mostly waits for: a virus scanner checks each one as it is
// opened, for a few milliseconds, however small it is. So what a scan needs from a file is kept in
// FST.scanned, and used as long as the file's size and times are what they were when it was read
// (the game trusts a song in its own cache on the same grounds). Kept are:
//   song.ini      all of it
//   notes.mid     the chart reader's answer and the MD5
//   notes.chart   those, and the text up to the end of its first section, which is all the
//                 game's own reader looks at for a song's details
// Only charts the chart readers are sure about are kept. One remembered file in kMemCheck is
// still read on every scan and compared; a difference forgets everything.
// The file ends with its own MD5, so a damaged one is never used. FST_REMEMBER=0 turns this off.
struct MemRec {
    uint64_t key;               // of the file's lower-case path (mem_key)
    uint64_t written, created;  // FILETIMEs
    uint32_t size;
    uint32_t at, len;           // the kept text's place in MemStore::text
    uint8_t md5[16];            // of the whole file
    uint8_t diffs[16];          // midscan::Result, for charts
    uint8_t kind, flags;
    uint8_t pad[6];
};
static_assert(sizeof(MemRec) == 80, "FST.scanned's layout");
enum : uint8_t { kMemIni, kMemMid, kMemChart };
enum : uint8_t { kMemPro = 1, kMemLyrics = 2, kMemVocals = 4, kMemVocalsClean = 8, kMemVocalsWarn = 16 };

static constexpr uint32_t kMemVersion = 1;  // raise it whenever midscan.h or chartscan.h can answer differently
static constexpr int kMemCheck = 512;
static constexpr size_t kMemMaxText = 64 << 10;
static constexpr size_t kMemChunk = 1 << 20;  // the text is packed in pieces of this size, on several threads

struct MemStore {
    std::vector<MemRec> recs;  // by key
    std::vector<uint8_t> text;
    const MemRec* find(uint64_t key) const {
        auto it = std::lower_bound(recs.begin(), recs.end(), key, [](const MemRec& r, uint64_t k) { return r.key < k; });
        return it != recs.end() && it->key == key ? &*it : nullptr;
    }
};
// A file read by this scan, to remember.
struct MemNew { MemRec rec; std::vector<uint8_t> text; };

static wchar_t g_memPath[MAX_PATH];
static std::mutex g_memFileMu;            // held while FST.scanned is read or written
static std::atomic<bool> g_memBad{false};  // a remembered file wasn't what was remembered: off until the game restarts
static const bool g_memEnabled = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"FST_REMEMBER", v, 4) && v[0] == L'0'); }();

static uint64_t mem_key(std::u16string_view path) {  // FNV-1a
    uint64_t h = 0xcbf29ce484222325;
    for (char16_t c : path) h = (h ^ (c & 0xff)) * 0x100000001b3, h = (h ^ (c >> 8)) * 0x100000001b3;
    return h;
}
static uint64_t mem_time(const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }
static bool mem_same_file(const MemRec& r, const WIN32_FILE_ATTRIBUTE_DATA& d) {
    return !d.nFileSizeHigh && r.size == d.nFileSizeLow && r.written == mem_time(d.ftLastWriteTime) && r.created == mem_time(d.ftCreationTime);
}

static midscan::Result mem_answer(const MemRec& r) {
    midscan::Result a;
    a.ok = true;
    std::copy_n(r.diffs, sizeof r.diffs, a.diffs);
    a.drumsPro = r.flags & kMemPro;
    a.lyrics = r.flags & kMemLyrics;
    a.hasVocals = r.flags & kMemVocals;
    a.vocalsClean = r.flags & kMemVocalsClean;
    a.vocalsWarn = r.flags & kMemVocalsWarn;
    return a;
}

// Where the first { } section of a .chart ends, found as the game's reader does (it stops at the
// first line in it that starts with a closing brace); 0 if it doesn't end.
static size_t mem_head(const std::vector<uint8_t>& d) {
    size_t i = 0, n = d.size();
    while (i < n && d[i] != '{') i++;
    for (i++; i < n; i++) {
        while (i < n && (d[i] == ' ' || d[i] == '\t' || d[i] == '\r' || d[i] == '\n')) i++;
        if (i < n && d[i] == '}') return i + 1;
        while (i < n && d[i] != '\n') i++;
    }
    return 0;
}

static bool mem_utf8(const std::vector<uint8_t>& d) {
    uint8_t any = 0;
    for (uint8_t c : d) any |= c;
    return any < 0x80 || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)d.data(), (int)d.size(), nullptr, 0) > 0;
}

// What to remember of a file that was just read. False: nothing, so it is read again next time.
static bool mem_make(MemNew& out, uint64_t key, uint8_t kind, const WIN32_FILE_ATTRIBUTE_DATA& d,
                     const std::vector<uint8_t>& data, const uint8_t* md5, const midscan::Result* a) {
    MemRec& r = out.rec;
    r = {};
    if (d.nFileSizeHigh || d.nFileSizeLow != data.size()) return false;  // changed since the scan listed it
    size_t keep = kind == kMemIni ? data.size() : 0;
    if (kind != kMemIni) {
        if (!a->ok || (a->hasVocals && !a->vocalsClean && !a->vocalsWarn)) return false;
        if (kind == kMemChart && (!mem_utf8(data) || !(keep = mem_head(data)))) return false;
        std::copy_n(a->diffs, sizeof r.diffs, r.diffs);
        r.flags = (uint8_t)((a->drumsPro ? kMemPro : 0) | (a->lyrics ? kMemLyrics : 0) | (a->hasVocals ? kMemVocals : 0) |
                            (a->vocalsClean ? kMemVocalsClean : 0) | (a->vocalsWarn ? kMemVocalsWarn : 0));
    }
    if (keep > kMemMaxText) return false;
    if (md5) std::copy_n(md5, 16, r.md5);
    else if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, (PUCHAR)data.data(), (ULONG)data.size(), r.md5, 16) != 0) return false;
    r.key = key;
    r.kind = kind;
    r.size = d.nFileSizeLow;
    r.written = mem_time(d.ftLastWriteTime);
    r.created = mem_time(d.ftCreationTime);
    r.len = (uint32_t)keep;
    out.text.assign(data.begin(), data.begin() + keep);
    return true;
}

// ---- the file: MemHeader, packed size of each piece (uint32), the pieces, the records, MD5 of all that
struct MemHeader { char magic[8]; uint32_t version, recs, chunks, pad; uint64_t text; };
static constexpr char kMemMagic[8] = {'F', 'S', 'T', 'S', 'C', 'A', 'N', '1'};

// Windows' own compression (cabinet.dll), quick kind.
struct MemPacker {
    using Create = BOOL(WINAPI*)(DWORD, void*, void**);
    using Run = BOOL(WINAPI*)(void*, const void*, SIZE_T, void*, SIZE_T, SIZE_T*);
    using Close = BOOL(WINAPI*)(void*);
    Create create[2]{}; Run run[2]{}; Close close[2]{};  // 0: pack, 1: unpack
    MemPacker() {
        HMODULE m = LoadLibraryExW(L"cabinet.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return;
        const char* names[2][3] = {{"CreateCompressor", "Compress", "CloseCompressor"}, {"CreateDecompressor", "Decompress", "CloseDecompressor"}};
        for (int i = 0; i < 2; i++) {
            create[i] = (Create)GetProcAddress(m, names[i][0]);
            run[i] = (Run)GetProcAddress(m, names[i][1]);
            close[i] = (Close)GetProcAddress(m, names[i][2]);
        }
    }
    bool ready() const { return create[0] && run[0] && close[0] && create[1] && run[1] && close[1]; }
    // Runs job(handle, i) for each i on a few threads; false if any of them failed.
    template <class F> bool each(int way, size_t n, int priority, F&& job) const {
        std::atomic<size_t> next{0};
        std::atomic<bool> ok{true};
        auto work = [&] {
            SetThreadPriority(GetCurrentThread(), priority);
            void* h = nullptr;
            if (!create[way](3 /* COMPRESS_ALGORITHM_XPRESS */, nullptr, &h)) { ok = false; return; }
            for (size_t i; ok && (i = next++) < n;) if (!job(h, i)) ok = false;
            close[way](h);
        };
        std::vector<std::thread> ths;
        for (size_t i = 0; i < std::min<size_t>(4, n); i++) ths.emplace_back(work);
        for (auto& t : ths) t.join();
        return ok;
    }
};
static const MemPacker& mem_packer() { static const MemPacker p; return p; }

static bool mem_read_file(std::vector<uint8_t>& d) {
    HANDLE h = CreateFileW(g_memPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    DWORD n = 0;
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > (LONGLONG)(sizeof(MemHeader) + 16) && sz.QuadPart < (1ll << 30);
    if (ok) { d.resize((size_t)sz.QuadPart); ok = ReadFile(h, d.data(), (DWORD)d.size(), &n, nullptr) && n == d.size(); }
    CloseHandle(h);
    return ok;
}

// Null: nothing usable is remembered.
static std::unique_ptr<MemStore> mem_load() {
    if (!g_memEnabled || g_memBad || !g_memPath[0] || !mem_packer().ready()) return nullptr;
    std::lock_guard<std::mutex> lk(g_memFileMu);
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    std::vector<uint8_t> d;
    if (!mem_read_file(d)) return nullptr;
    uint8_t md5[16];
    const size_t body = d.size() - 16;
    auto bad = [](const char* why) { logf("remembered files: %s; starting over", why); return nullptr; };
    if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, d.data(), (ULONG)body, md5, 16) != 0 || memcmp(md5, d.data() + body, 16) != 0) return bad("FST.scanned is damaged");
    MemHeader h;
    std::copy_n(d.data(), sizeof h, (uint8_t*)&h);  // mem_read_file has made sure there is that much
    if (memcmp(h.magic, kMemMagic, 8) != 0 || h.version != kMemVersion) return bad("FST.scanned is from another FST version");
    if (h.text > (1ull << 30) || h.chunks != (h.text + kMemChunk - 1) / kMemChunk || sizeof h + 4ull * h.chunks > body) return bad("FST.scanned doesn't add up");
    std::vector<uint32_t> packed(h.chunks);
    std::copy_n(d.data() + sizeof h, 4 * packed.size(), (uint8_t*)packed.data());
    std::vector<size_t> at(h.chunks + 1, sizeof h + 4 * packed.size());
    for (size_t i = 0; i < packed.size(); i++) at[i + 1] = at[i] + packed[i];
    if (at.back() + (uint64_t)h.recs * sizeof(MemRec) != body) return bad("FST.scanned doesn't add up");
    auto m = std::make_unique<MemStore>();
    m->text.resize((size_t)h.text);
    m->recs.resize(h.recs);
    std::copy_n(d.data() + at.back(), m->recs.size() * sizeof(MemRec), (uint8_t*)m->recs.data());
    bool ok = mem_packer().each(1, h.chunks, THREAD_PRIORITY_NORMAL, [&](void* p, size_t i) {
        size_t want = std::min(kMemChunk, m->text.size() - i * kMemChunk);
        SIZE_T got = 0;
        return mem_packer().run[1](p, d.data() + at[i], packed[i], m->text.data() + i * kMemChunk, want, &got) && got == want;
    });
    for (const MemRec& r : m->recs) ok = ok && (uint64_t)r.at + r.len <= h.text;
    if (!ok) return bad("FST.scanned couldn't be unpacked");
    QueryPerformanceCounter(&t1);
    logf("remembered files: %zu from earlier scans, loaded in %.2f s", m->recs.size(), (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart);
    return m;
}

static bool mem_write_file(MemStore& m) {
    std::sort(m.recs.begin(), m.recs.end(), [](const MemRec& a, const MemRec& b) { return a.key < b.key; });
    MemHeader h{};
    std::copy_n(kMemMagic, 8, h.magic);
    h.version = kMemVersion;
    h.recs = (uint32_t)m.recs.size();
    h.text = m.text.size();
    h.chunks = (uint32_t)((m.text.size() + kMemChunk - 1) / kMemChunk);
    std::vector<std::vector<uint8_t>> parts(h.chunks);
    bool ok = mem_packer().each(0, h.chunks, THREAD_PRIORITY_LOWEST, [&](void* p, size_t i) {
        size_t n = std::min(kMemChunk, m.text.size() - i * kMemChunk);
        SIZE_T got = 0;
        parts[i].resize(n + (64 << 10));
        if (!mem_packer().run[0](p, m.text.data() + i * kMemChunk, n, parts[i].data(), parts[i].size(), &got)) return false;
        parts[i].resize(got);
        return true;
    });
    if (!ok) return false;
    std::vector<uint8_t> d((uint8_t*)&h, (uint8_t*)&h + sizeof h);
    auto add = [&](const void* p, size_t n) { d.insert(d.end(), (const uint8_t*)p, (const uint8_t*)p + n); };
    for (auto& p : parts) { uint32_t n = (uint32_t)p.size(); add(&n, 4); }
    for (auto& p : parts) add(p.data(), p.size());
    add(m.recs.data(), m.recs.size() * sizeof(MemRec));
    uint8_t md5[16];
    if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, d.data(), (ULONG)d.size(), md5, 16) != 0) return false;
    add(md5, 16);
    // Written whole beside it first, so the game closing halfway leaves the old one.
    std::wstring tmp = std::wstring(g_memPath) + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    ok = WriteFile(f, d.data(), (DWORD)d.size(), &n, nullptr) && n == d.size();
    ok = CloseHandle(f) && ok;
    ok = ok && MoveFileExW(tmp.c_str(), g_memPath, MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

// After a scan, on a thread of its own: what was remembered before plus what this scan read. `alive`
// (sorted) holds the keys of the files that are still there; null: not known, so everything is kept.
static void mem_save(std::unique_ptr<MemStore> old, std::vector<MemNew> learned, std::unique_ptr<std::vector<uint64_t>> alive) {
    std::thread([old = std::move(old), learned = std::move(learned), alive = std::move(alive)]() mutable {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        std::lock_guard<std::mutex> lk(g_memFileMu);
        if (g_memBad) { DeleteFileW(g_memPath); return; }
        std::unordered_set<uint64_t> again;
        MemStore m;
        m.recs.reserve(learned.size() + (old ? old->recs.size() : 0));
        auto add = [&](MemRec r, const uint8_t* text) {
            r.at = (uint32_t)m.text.size();
            m.text.insert(m.text.end(), text, text + r.len);
            m.recs.push_back(r);
        };
        for (const MemNew& n : learned) if (again.insert(n.rec.key).second) add(n.rec, n.text.data());
        if (old)
            for (const MemRec& r : old->recs)
                if (!again.count(r.key) && (!alive || std::binary_search(alive->begin(), alive->end(), r.key))) add(r, old->text.data() + r.at);
        old.reset();
        if (mem_write_file(m)) logf("remembered files: %zu saved (%zu new)", m.recs.size(), again.size());
        else logf("remembered files: couldn't be saved");
    }).detach();
}
