// fst_samecache.h: part of fst.cpp, split out only to keep files small. It is included by
// fst.cpp at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: not saving a song cache that hasn't changed.

// ---------------------------------------------------------------- unchanged song cache
// At the end of every scan the game writes all of songcache.bin again. When a rescan found nothing
// new that gives the same file, byte for byte, so FST leaves it alone if:
//   - nobody has touched the file since this scan loaded it;
//   - none of the songs in it has a changed song.ini or chart, or a video that came or went. The game
//     keeps those songs where they are in its list and notes them in two lists of its own;
//   - the scan added no song except the built-in ones (.srb), which it reads again every time;
//   - it wrote to no song.ini;
//   - the file has as many songs as the game now has, as many texts in each name table, and the
//     same checksum over the whole list.
// The first time that is so, and one time in kSameCheck after that, the game saves anyway and the
// two files are compared; a difference turns this off. FST_SAMECACHE=0 turns it off too.
//
// songcache.bin starts with: version (int32), the list's checksum (16 bytes), seven name tables (a byte
// for which one, a count (int32), that many texts, each with its length first), the number of songs (int32).
static constexpr uint32_t kCacheVersion = 0x135257b;
static constexpr uintptr_t RVA_ListChecksumTypeInfo = 0x3cae7c0;  // static field 0: the list's checksum
static constexpr size_t kScannerCachePath = 0x88, kScannerState = 0x9c;
static constexpr size_t kScannerNewCharts = 0x10, kScannerNewInis = 0x18;  // List<SongEntry>: cached songs to read again
static constexpr int32_t kStateSaving = 5;
static constexpr int kSameCheck = 32;
static const bool g_sameEnabled = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"FST_SAMECACHE", v, 4) && v[0] == L'0'); }();
static std::atomic<int> g_samePassed{0};
static std::atomic<bool> g_sameOff{false};

struct CacheFacts { uint8_t checksum[16]; int32_t names[kNameTables]; int32_t songs; };
struct SameCache { bool known = false; WIN32_FILE_ATTRIBUTE_DATA file; int32_t before = -1; };
static thread_local SameCache t_same;  // this scan's; `before`: songs there were when its folder loop began

static std::u16string cache_path(Il2CppObject* scanner) {
    Il2CppString* s = at<Il2CppString*>(scanner, kScannerCachePath);
    return s && s->length > 0 ? os_path(std::u16string(s->chars, (size_t)s->length)) : std::u16string();
}

static bool cache_file(Il2CppObject* scanner, WIN32_FILE_ATTRIBUTE_DATA& a) {
    std::u16string p = cache_path(scanner);
    return !p.empty() && GetFileAttributesExW((LPCWSTR)p.c_str(), GetFileExInfoStandard, &a);
}

// The songs the game has now; -1 if that can't be told.
static int32_t library_size(Il2CppArray** items = nullptr) {
    void* cls = *(void**)(g_base + RVA_SongListOwnerTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    Il2CppObject* list = statics ? *(Il2CppObject**)statics : nullptr;
    Il2CppArray* a = list ? at<Il2CppArray*>(list, 0x10) : nullptr;
    int32_t n = list ? at<int32_t>(list, 0x18) : -1;
    if (!a || n < 0 || (uintptr_t)n > a->max_length) return -1;
    if (items) *items = a;
    return n;
}

// How many texts each of the game's name tables has.
static bool name_counts(int32_t (&out)[kNameTables]) {
    void* cls = *(void**)(g_base + RVA_SongListOwnerTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    Il2CppObject* dict = statics ? at<Il2CppObject*>(statics, kLibNameTables) : nullptr;
    Il2CppArray* entries = dict ? at<Il2CppArray*>(dict, 0x18) : nullptr;
    if (!entries || at<int32_t>(dict, 0x20) != kNameTables || entries->max_length < (uintptr_t)kNameTables) return false;
    struct Entry { int32_t hash, next; uint8_t key; Il2CppObject* list; };
    auto* e = (Entry*)((uint8_t*)entries + kArrayData);
    for (int i = 0; i < kNameTables; i++) {
        if (e[i].key != i || e[i].hash < 0 || !e[i].list) return false;
        out[i] = at<int32_t>(e[i].list, 0x18);
    }
    return true;
}

static bool parse_cache(const uint8_t* p, size_t n, CacheFacts& f) {
    const uint8_t* const e = p + n;
    auto i32 = [&](int32_t& v) { if (e - p < 4) return false; std::copy_n(p, 4, (uint8_t*)&v); p += 4; return true; };
    int32_t version;
    if (!i32(version) || (uint32_t)version != kCacheVersion || e - p < 16) return false;
    std::copy_n(p, 16, f.checksum);
    p += 16;
    for (int t = 0; t < kNameTables; t++) {
        if (p == e || *p++ != t || !i32(f.names[t]) || f.names[t] < 0) return false;
        for (int32_t i = 0; i < f.names[t]; i++) {
            size_t len = 0;
            for (int shift = 0;; shift += 7) {
                if (p == e || shift > 28) return false;
                len |= (size_t)(*p & 127) << shift;
                if (*p++ < 128) break;
            }
            if ((size_t)(e - p) < len) return false;
            p += len;
        }
    }
    return i32(f.songs);
}

static bool read_cache_facts(const std::u16string& path, CacheFacts& f) {
    HANDLE h = CreateFileW((LPCWSTR)path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = false;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0)
        if (HANDLE m = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
            if (void* v = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0)) { ok = parse_cache((const uint8_t*)v, (size_t)sz.QuadPart, f); UnmapViewOfFile(v); }
            CloseHandle(m);
        }
    CloseHandle(h);
    return ok;
}

// Called when the scan's cache load is done, and when its folder loop starts.
static void same_loaded(Il2CppObject* scanner) {
    t_same = {};
    for (size_t list : {kScannerNewCharts, kScannerNewInis})
        if (Il2CppObject* songs = at<Il2CppObject*>(scanner, list); !songs || at<int32_t>(songs, 0x18) != 0) return;
    t_same.known = g_sameEnabled && !g_sameOff && cache_file(scanner, t_same.file);
}
static void same_loop() { t_same.before = library_size(); }

static bool same_cache_checked(Il2CppObject* scanner, const SameCache& s) {
    WIN32_FILE_ATTRIBUTE_DATA now;
    if (!cache_file(scanner, now) || now.nFileSizeLow != s.file.nFileSizeLow || now.nFileSizeHigh != s.file.nFileSizeHigh ||
        memcmp(&now.ftLastWriteTime, &s.file.ftLastWriteTime, sizeof(FILETIME)) != 0) return false;
    Il2CppArray* items = nullptr;
    const int32_t n = library_size(&items);
    if (n <= 0 || n < s.before) return false;
    auto** song = (Il2CppObject**)((uint8_t*)items + kArrayData);
    for (int32_t i = s.before; i < n; i++) if (!song[i] || !at<uint8_t>(song[i], 0xb2 /* isEnc */)) return false;
    void* cls = *(void**)(g_base + RVA_ListChecksumTypeInfo);
    void* sum = cls ? at<void*>(cls, 0xb8) : nullptr;
    int32_t names[kNameTables];
    CacheFacts f;
    return sum && name_counts(names) && read_cache_facts(cache_path(scanner), f) && f.songs == n &&
           memcmp(f.names, names, sizeof names) == 0 && memcmp(f.checksum, sum, 16) == 0;
}

// Would saving now give the file that is there already? Names must have been tidied (drop_repeated_names).
static bool same_cache(Il2CppObject* scanner, bool wroteInis) {
    const SameCache s = t_same;
    t_same = {};
    if (!s.known || s.before < 0 || wroteInis) return false;
    __try {
        return same_cache_checked(scanner, s);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static std::vector<uint8_t> whole_file(const std::u16string& path) {
    std::vector<uint8_t> d;
    if (!read_whole(path, d)) d.clear();
    return d;
}
static void mid_check_save();

// What to do about saving: as always; not at all; or save and compare with `was`, the file as it is.
enum class SaveCache { kSave, kSkip, kCompare };
static SaveCache same_plan(Il2CppObject* scanner, bool wroteInis, std::vector<uint8_t>& was) {
    if (!same_cache(scanner, wroteInis)) return SaveCache::kSave;
    if (g_samePassed && GetTickCount64() / 1000 % kSameCheck != 0) {
        *(int32_t*)((uint8_t*)scanner + kScannerState) = kStateSaving;  // what the scanning screen shows
        logf("song cache write: nothing has changed; left as it is");
        return SaveCache::kSkip;
    }
    was = whole_file(cache_path(scanner));
    return was.empty() ? SaveCache::kSave : SaveCache::kCompare;
}

static void same_compare(Il2CppObject* scanner, const std::vector<uint8_t>& was) {
    const bool same = whole_file(cache_path(scanner)) == was;
    if (!same) g_sameOff = true;
    if (g_samePassed.exchange(same) != (int)same) mid_check_save();
    logf("song cache write: unchanged-cache self-check %s", same ? "passed" : "FAILED; it is saved after every scan");
}
