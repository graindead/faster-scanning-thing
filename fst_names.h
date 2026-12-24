// fst_names.h: part of fst.cpp, split out only to keep files small. It is included by
// fst.cpp at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: keeping repeated names out of the song cache.

// ---------------------------------------------------------------- repeated names in the song cache
// songcache.bin starts with seven tables of text (names, artists, albums, genres, years,
// charters, playlists); each song stores its place in each table. Loading the cache fills
// the tables but not the lookup the game uses to avoid adding a text twice, so every rescan
// adds a second copy of the texts of every song it reads again (songs left out as duplicates
// or bad are read again every time), and the copies are saved with the cache. They are never
// removed: a cache that had been through 300 rescans held 1.19 million texts, 56,000 of them
// different, all of it loaded at every start and every rescan.
// Just before the cache is written, FST keeps the first copy of each text, gives the entries
// that used another copy the first one's place, and shortens the tables. Before changing
// anything it checks that every song's places lead to its own texts; if one doesn't, or
// anything looks unusual, nothing is touched. FST_NAMES=0 turns this off.
static constexpr int kNameTables = 7;
static constexpr size_t kLibNameTables = 0x80;   // static Dictionary<byte enum, List<MetadataValue>>
static constexpr size_t kSongNames = 0x88;       // SongEntry: MetadataValue[7]
static constexpr size_t kNameText = 0x10, kNameIndex = 0x28, kNameType = 0x2c;  // MetadataValue
static const bool g_namesEnabled = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"FST_NAMES", v, 4) && v[0] == L'0'); }();

struct NameTable { Il2CppObject* list; Il2CppArray* items; int32_t size; };
struct StrayName { Il2CppObject* value; int32_t table, index; };  // used by a song, but not itself in the table

static bool same_text(Il2CppString* a, Il2CppString* b) {
    return a && b && a->length == b->length && memcmp(a->chars, b->chars, (size_t)a->length * 2) == 0;
}

// Finds the tables and checks them and every song against them. Changes nothing; false: leave them alone.
static bool read_name_tables(Il2CppArray* songs, int32_t nSongs, NameTable (&t)[kNameTables], std::vector<StrayName>& strays) {
    __try {
        void* cls = *(void**)(g_base + RVA_SongListOwnerTypeInfo);
        void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
        Il2CppObject* dict = statics ? at<Il2CppObject*>(statics, kLibNameTables) : nullptr;
        Il2CppArray* entries = dict ? at<Il2CppArray*>(dict, 0x18) : nullptr;
        if (!entries || at<int32_t>(dict, 0x20) != kNameTables || entries->max_length < (uintptr_t)kNameTables) return false;
        struct Entry { int32_t hash, next; uint8_t key; Il2CppObject* list; };
        static_assert(sizeof(Entry) == 24, "Dictionary entry layout");
        auto* e = (Entry*)((uint8_t*)entries + kArrayData);
        for (int i = 0; i < kNameTables; i++) {
            if (e[i].key != i || e[i].hash < 0 || !e[i].list) return false;
            t[i].list = e[i].list;
            t[i].items = at<Il2CppArray*>(e[i].list, 0x10);
            t[i].size = at<int32_t>(e[i].list, 0x18);
            if (!t[i].items || t[i].size < 0 || (uintptr_t)t[i].size > t[i].items->max_length) return false;
            auto** v = (Il2CppObject**)((uint8_t*)t[i].items + kArrayData);
            for (int32_t j = 0; j < t[i].size; j++)
                if (!v[j] || !at<Il2CppString*>(v[j], kNameText) || at<int32_t>(v[j], kNameIndex) != j || at<uint8_t>(v[j], kNameType) != i) return false;
        }
        auto** song = (Il2CppObject**)((uint8_t*)songs + kArrayData);
        for (int32_t s = 0; s < nSongs; s++) {
            Il2CppArray* names = song[s] ? at<Il2CppArray*>(song[s], kSongNames) : nullptr;
            if (!names || names->max_length != kNameTables) return false;
            auto** n = (Il2CppObject**)((uint8_t*)names + kArrayData);
            for (int i = 0; i < kNameTables; i++) {
                if (!n[i]) return false;
                int32_t j = at<int32_t>(n[i], kNameIndex);
                if (j < 0 || j >= t[i].size) return false;
                Il2CppObject* own = ((Il2CppObject**)((uint8_t*)t[i].items + kArrayData))[j];
                if (own == n[i]) continue;
                if (!same_text(at<Il2CppString*>(own, kNameText), at<Il2CppString*>(n[i], kNameText))) return false;
                strays.push_back({n[i], i, j});
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void drop_repeated_names(Il2CppArray* songs, int32_t nSongs) {
    if (!g_namesEnabled || !p_wbarrier_arr) return;
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    NameTable t[kNameTables];
    std::vector<StrayName> strays;
    if (!read_name_tables(songs, nSongs, t, strays)) { logf("song cache names: not laid out as expected; left alone"); return; }
    size_t before = 0, after = 0;
    std::vector<int32_t> place[kNameTables];  // old place -> new place
    for (int i = 0; i < kNameTables; i++) {
        auto** v = (Il2CppObject**)((uint8_t*)t[i].items + kArrayData);
        std::unordered_map<std::u16string_view, int32_t> first;
        place[i].resize((size_t)t[i].size);
        for (int32_t j = 0; j < t[i].size; j++) {
            Il2CppString* s = at<Il2CppString*>(v[j], kNameText);
            place[i][j] = first.emplace(std::u16string_view(s->chars, (size_t)s->length), (int32_t)first.size()).first->second;
        }
        before += (size_t)t[i].size;
        after += first.size();
    }
    if (after == before) return;
    for (const StrayName& s : strays) *(int32_t*)((uint8_t*)s.value + kNameIndex) = place[s.table][s.index];
    for (int i = 0; i < kNameTables; i++) {
        auto** v = (Il2CppObject**)((uint8_t*)t[i].items + kArrayData);
        int32_t kept = 0;
        for (int32_t j = 0; j < t[i].size; j++) {
            Il2CppObject* value = v[j];
            *(int32_t*)((uint8_t*)value + kNameIndex) = place[i][j];
            if (place[i][j] == kept) { if (kept != j) p_wbarrier_arr(t[i].items, (void**)&v[kept], value); kept++; }
        }
        if (kept == t[i].size) continue;
        std::fill(v + kept, v + t[i].size, nullptr);
        *(int32_t*)((uint8_t*)t[i].list + 0x18) = kept;
        ++*(int32_t*)((uint8_t*)t[i].list + 0x1c);  // the list's version, as its own methods do
    }
    QueryPerformanceCounter(&t1);
    logf("song cache names: %zu repeated names dropped, %zu kept, in %.2f s", before - after, after, (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart);
}
