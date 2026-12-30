// fst_native.h: part of fst.cpp, split out only to keep files small. It is included by
// fst.cpp at exactly this point and relies on everything declared before it there;
// it is not a standalone header. Contents: native MD5, the native .mid / .chart chart step and the scan timing log.

// ---------------------------------------------------------------- native MD5
// Same digest as the managed MD5 (it's MD5), computed by Windows instead.
// The first call runs both and compares; any mismatch or unusual argument
// falls back to the game's own code.
using ComputeHashFn = Il2CppArray* (*)(Il2CppObject*, Il2CppArray*, int32_t, int32_t, void*);
static ComputeHashFn game_ComputeHash;
static Il2CppArray* (*p_array_new_specific)(void* arrayClass, uintptr_t n);
static std::atomic<void*> g_byteArrayClass{nullptr};  // set after a verified first call
static std::atomic<bool> g_md5Off{false};
static std::atomic<uint64_t> g_md5Fast{0};

// Set while the native chart step asks for the checksum: the array it has just compared with t_lastChart.
static thread_local const Il2CppArray* t_sameAsPre = nullptr;
static thread_local const PfFile* t_samePre = nullptr;

static Il2CppArray* fast_compute_hash(Il2CppObject* alg, Il2CppArray* data, int32_t offset, int32_t count, void* mi) {
    void* cls = g_byteArrayClass.load(std::memory_order_acquire);
    bool argsOk = data && offset == 0 && count >= 0 && (uintptr_t)count <= data->max_length;
    if (g_md5Off || !argsOk || (cls && data->obj.klass != cls)) return game_ComputeHash(alg, data, offset, count, mi);
    uint8_t digest[16];
    PfFile* pre = t_lastChart.get();
    if (cls && pre && pre->data.size() == (size_t)count &&
        ((data == t_sameAsPre && pre == t_samePre) || memcmp(pre->data.data(), (uint8_t*)data + kArrayData, (size_t)count) == 0)) {
        std::copy_n(pre->md5, sizeof digest, digest);  // same bytes, so same digest
        if (Prefetch* p = g_pf.load()) p->md5Hits++;
    } else if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, (PUCHAR)data + kArrayData, (ULONG)count, digest, 16) != 0) {
        return game_ComputeHash(alg, data, offset, count, mi);
    }
    if (!cls) {
        Il2CppArray* ref = game_ComputeHash(alg, data, offset, count, mi);
        bool same = ref && ref->max_length == 16 && ref->obj.klass == data->obj.klass &&
                    memcmp((uint8_t*)ref + kArrayData, digest, 16) == 0;
        if (same) g_byteArrayClass.store(data->obj.klass, std::memory_order_release);
        else g_md5Off = true;
        logf("native MD5 self-check %s", same ? "passed" : "FAILED; using the game's MD5");
        return ref;
    }
    Il2CppArray* out = p_array_new_specific(cls, 16);
    std::copy_n(digest, sizeof digest, (uint8_t*)out + kArrayData);  // out is a 16-byte array
    g_md5Fast.fetch_add(1, std::memory_order_relaxed);
    return out;
}

// ---------------------------------------------------------------- native .mid chart step
// The scan's chart step (RVA 0xc6e50, bool (SongScanner*, SongEntry*, MI*)) parses the
// whole chart into note objects, keeps a few facts, and throws the rest away:
//   chart = song.LoadChart(true, false, false); if (!chart || !chart.loaded) return false
//   if (chart.vocalsUnmatched) scanner.list38.Add(folder)            // badsongs warning
//   song.tracksAvailable = bits per instrument/difficulty with notes (drums: + ProDrums bits)
//   song.lyrics = chart.lyrics.Count > 0; (a lyric with U+FFFD -> scanner.list30, never for MIDI)
//   if (song.tracksAvailable == 0) { scanner.list70.Add(folder); return false }
//   ok = song.isEnc || song.ComputeChecksum(false)
//   if (!allowDuplicates && Library.TryGetByChecksum(song.checksum, out other) && other.checksum == song.checksum && other != song)
//       scanner.list68.Add(other.folder + " (" + song.folder + ")")
//   return ok
// For a .mid, midscan.h works out the same tracks and lyrics straight from the bytes
// (checked against the game on a 9,235-song library: no differences). When it gives a
// clear answer, the step below does the rest itself with the game's own functions.
// Anything midscan isn't sure about (unusual MIDI, vocals that could raise the
// warning) runs the game's step. The first kMidCheck eligible charts of each session
// also run the game's step and compare; any difference turns the native path off.
// FST_MIDSCAN=0 turns it off; FST_MIDSCAN=check compares every chart (no speedup).
static constexpr uintptr_t RVA_ChartStep = 0x387a80;
static const uint8_t kChartStepPrologue[7] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x18};
static constexpr uintptr_t RVA_IsMidiChart = 0x163d50;         // bool (SongEntry*, MI*)
static constexpr uintptr_t RVA_FileCacheGet = 0x1bb2f0;        // ValueTuple<byte[],int>* (ret*, string path, MI*)
static constexpr uintptr_t RVA_ComputeChecksum = 0x161650;     // bool (SongEntry*, bool, MI*)
static constexpr uintptr_t RVA_SettingGet = 0x2118cd0;         // bool (Setting*, MI*)
static constexpr uintptr_t RVA_SettingsTypeInfo = 0x3ca6c38;   // static +0x1e0: "allow duplicate songs"
static constexpr uintptr_t RVA_LibraryTypeInfo = 0x3cabc38;
static constexpr uintptr_t RVA_TryGetByChecksum = 0x22a1d0;    // bool (Checksum*, SongEntry** out, MI*)
static constexpr uintptr_t RVA_ChecksumEquals = 0x2134220;     // bool (Checksum*, Checksum*, MI*)
static constexpr uintptr_t RVA_StringConcat4 = 0x19816b0;      // string (s0, s1, s2, s3, MI*)
static constexpr uintptr_t RVA_ListAdd = 0x2c579a0;            // void (List<T>*, T, MI*) shared generic
static constexpr uintptr_t RVA_ListStringAddMI = 0x3cc7ac8;    // MethodInfo* slot used by the chart step
static constexpr uintptr_t RVA_StrOpenParen = 0x3cccc78;       // " (" literal slot
static constexpr uintptr_t RVA_StrCloseParen = 0x3cf2350;      // ")" literal slot
static constexpr uintptr_t RVA_ChartStepInit1 = 0x3f1b9b7;     // the step's metadata-init flags: set once it
static constexpr uintptr_t RVA_ChartStepInit2 = 0x3f1b9b8;     // has run (and resolved the slots above)
static constexpr int kMidCheck = 200;
// SongEntry fields
static constexpr size_t kSeTracks = 0x20, kSeFolder = 0x30, kSeChecksum = 0x38, kSeChecksumText = 0x48, kSeScores = 0x60, kSeLyrics = 0x90,
                        kSeForcePro = 0x92, kSeForceFive = 0x93, kSeIsEnc = 0xb2, kSeIsSng = 0xb3;
static constexpr size_t kScoresChecksum = 0x10;  // the song's scores hold a copy of its checksum
static std::atomic<bool> g_memSumsOff{false};
// SongScanner lists
static constexpr size_t kScVocalsWarn = 0x38, kScDuplicates = 0x68, kScNoInstruments = 0x70;

using ChartStepFn = bool (*)(Il2CppObject*, Il2CppObject*, void*);
struct BytesTuple { Il2CppArray* arr; int32_t count; int32_t pad; };
static ChartStepFn orig_ChartStep;
static bool (*game_IsMidiChart)(Il2CppObject*, void*);
static BytesTuple* (*game_FileCacheGet)(BytesTuple*, Il2CppString*, void*);
static bool (*game_ComputeChecksum)(Il2CppObject*, bool, void*);
static bool (*game_SettingGet)(Il2CppObject*, void*);
static bool (*game_TryGetByChecksum)(const void*, Il2CppObject**, void*);
static bool (*game_ChecksumEquals)(const void*, const void*, void*);
static Il2CppString* (*game_Concat4)(Il2CppString*, Il2CppString*, Il2CppString*, Il2CppString*, void*);
static void (*game_ListAdd)(Il2CppObject*, Il2CppObject*, void*);
// One of these per chart type the native step reads (.mid via midscan.h, .chart via
// chartscan.h). FST_MIDSCAN / FST_CHARTSCAN: 0 = off, check = compare every chart.
struct NativeStep {
    const char* name;
    bool checkAll, envOff;
    std::atomic<bool> off{false};
    std::atomic<int> checked{0}, saved{-1};
    std::atomic<uint64_t> seen{0}, native{0}, game{0}, unsure{0}, dup{0}, warned{0}, pre{0};
    NativeStep(const char* n, const wchar_t* var) : name(n) {
        wchar_t v[8] = {};
        bool set = GetEnvironmentVariableW(var, v, 8) != 0;
        checkAll = set && !_wcsicmp(v, L"check");
        envOff = set && v[0] == L'0';
    }
};
static NativeStep g_mid(".mid", L"FST_MIDSCAN"), g_chart(".chart", L"FST_CHARTSCAN");

// The self-check's progress is kept in FST.midcheck in FST's folder, so it carries over
// between game sessions: once kMidCheck charts of a type have matched with this FST
// version, later sessions (and small F9 rescans) skip straight to the native path. After
// that, one chart in kMidSpotCheck is still compared. A failure resets that count to 0.
static constexpr int kMidSpotCheck = 512;
static wchar_t g_midCheckPath[MAX_PATH];
static std::mutex g_midCheckMu;

// The folder walk's self-check (see hk_EnumerateFiles3) is kept there too: 1 once a
// walk of the Songs folders has matched the game's own walk with this FST version.
static std::atomic<int> g_walkSaved{-1}, g_sameSaved{-1};  // and the unchanged song cache's (fst_samecache.h)

static void mid_check_save() {
    if (!g_midCheckPath[0] || g_mid.checkAll || g_chart.checkAll) return;
    std::lock_guard<std::mutex> lk(g_midCheckMu);
    int m = std::min(g_mid.checked.load(), kMidCheck), c = std::min(g_chart.checked.load(), kMidCheck), w = g_walkPassed.load(), s = g_samePassed.load();
    bool sameM = g_mid.saved.exchange(m) == m, sameC = g_chart.saved.exchange(c) == c, sameW = g_walkSaved.exchange(w) == w, sameS = g_sameSaved.exchange(s) == s;
    if (sameM && sameC && sameW && sameS) return;
    if (FILE* f = _wfopen(g_midCheckPath, L"w")) { fprintf(f, "FST %s .mid self-check %d .chart self-check %d folder walk %d song cache %d\n", kVersion, m, c, w, s); fclose(f); }
}

static void mid_check_load() {
    if (!g_midCheckPath[0] || g_mid.checkAll || g_chart.checkAll) return;
    FILE* f = _wfopen(g_midCheckPath, L"r");
    if (!f) return;
    char line[256] = {};
    bool read = fgets(line, sizeof line, f) != nullptr;
    fclose(f);
    // "FST <version> .mid self-check <n> .chart self-check <n> folder walk <0|1> song cache <0|1>"
    std::string prefix = std::string("FST ") + kVersion + " ";
    int m = 0, c = 0, w = 0, s = 0;
    bool ok = read && std::string_view(line).substr(0, prefix.size()) == prefix &&
              sscanf(line + prefix.size(), ".mid self-check %d .chart self-check %d folder walk %d song cache %d", &m, &c, &w, &s) >= 2 && m >= 0 && c >= 0;
    if (!ok) return;
    g_walkPassed = w == 1; g_walkSaved = w == 1;
    g_samePassed = s == 1; g_sameSaved = s == 1;
    if (w == 1) logf("folder walk: self-check already passed with this version (FST.midcheck)");
    for (auto* k : {&g_mid, &g_chart}) {
        int n = std::min(k == &g_mid ? m : c, kMidCheck);
        k->checked = n; k->saved = n;
        if (n == kMidCheck) logf("native %s step: self-check already passed with this version (FST.midcheck); spot-checking 1 chart in %d", k->name, kMidSpotCheck);
        else if (n) logf("native %s step: %d of %d self-check charts already matched (FST.midcheck)", k->name, n, kMidCheck);
    }
}

static bool ends_with_ci(Il2CppString* s, const char16_t* suf) {
    size_t n = std::char_traits<char16_t>::length(suf);
    if (!s || (size_t)s->length < n) return false;
    const char16_t* p = s->chars + s->length - n;
    for (size_t i = 0; i < n; i++) {
        char16_t a = p[i], b = suf[i];
        if (a >= u'A' && a <= u'Z') a = (char16_t)(a + 32);
        if (a != b) return false;
    }
    return true;
}

static int32_t list_size(Il2CppObject* list) { return list ? at<int32_t>(list, 0x18) : -1; }

// The game's "allow duplicate songs" setting, or -1 if it can't be read safely.
static int allow_duplicates() {
    void* k = *(void**)(g_base + RVA_SettingsTypeInfo);
    if (!k || !at<int32_t>(k, 0xe0)) return -1;
    void* statics = at<void*>(k, 0xb8);
    Il2CppObject* s = statics ? at<Il2CppObject*>(statics, 0x1e0) : nullptr;
    if (!s) return -1;
    return game_SettingGet(s, nullptr) ? 1 : 0;
}

static bool hk_ChartStep(Il2CppObject* scanner, Il2CppObject* song, void* mi) {
    if (!scanner || !song || at<uint8_t>(song, kSeIsEnc) || at<uint8_t>(song, kSeIsSng) || !at<Il2CppObject*>(song, kSeScores))
        return orig_ChartStep(scanner, song, mi);
    bool isMid = game_IsMidiChart(song, nullptr);
    NativeStep& k = isMid ? g_mid : g_chart;
    if (k.envOff || k.off.load(std::memory_order_relaxed)) return orig_ChartStep(scanner, song, mi);
    Il2CppString* path = game_GetChartPath(song, nullptr);
    if (!path || (!isMid && !ends_with_ci(path, u".chart"))) return orig_ChartStep(scanner, song, mi);
    Prefetch* const ahead = t_inScanLoop ? g_pf.load(std::memory_order_acquire) : nullptr;
    const MemRec* mem = ahead && !g_memSumsOff ? pf_mem_chart(ahead, path, isMid) : nullptr;  // an earlier scan's answer: the chart isn't opened
    BytesTuple bt{};
    BytesTuple* got = mem ? nullptr : game_FileCacheGet(&bt, path, nullptr);  // the same cached bytes the game's step reads
    if (!mem && (!got || !got->arr || got->count <= 0 || (uintptr_t)got->count > got->arr->max_length)) return orig_ChartStep(scanner, song, mi);
    const uint8_t* bytes = mem ? nullptr : (const uint8_t*)got->arr + kArrayData;
    size_t nBytes = mem ? 0 : (size_t)got->count;
    // The read-ahead workers have usually read this chart already: use their answer when it is
    // for these exact bytes (the chart just served to the game), else read it here.
    PfFile* pre = t_lastChart.get();
    bool usePre = !mem && pre && pre->scanned && pre->mid == isMid && pre->data.size() == nBytes && memcmp(pre->data.data(), bytes, nBytes) == 0;
    if (!usePre && !mem) {
        // .mid charts reach the file cache through a pooled read FST doesn't serve; the
        // read-ahead copy of the same path still has the answer and the MD5.
        if (Prefetch* pf = g_pf.load(std::memory_order_acquire); pf && t_inScanLoop) {
            if (auto f = pf_take(pf, path); f && f->scanned && !f->remembered && f->mid == isMid && f->data.size() == nBytes &&
                                             memcmp(f->data.data(), bytes, nBytes) == 0) {
                t_lastChart = std::move(f);  // also lets the MD5 below reuse its digest
                pre = t_lastChart.get();
                usePre = true;
            }
        }
    }
    midscan::Result r = mem ? mem_answer(*mem) : usePre ? pre->scan : isMid ? midscan::scan(bytes, nBytes) : chartscan::scan(bytes, nBytes);
    if (usePre) k.pre++;
    if (!r.ok || (r.hasVocals && !r.vocalsClean && !r.vocalsWarn)) { k.unsure++; return orig_ChartStep(scanner, song, mi); }
    uint64_t tracks = midscan::tracks_available(r, at<uint8_t>(song, kSeForcePro) != 0, at<uint8_t>(song, kSeForceFive) != 0);

    bool ready = *(volatile uint8_t*)(g_base + RVA_ChartStepInit1) && *(volatile uint8_t*)(g_base + RVA_ChartStepInit2);
    bool passed = k.checked.load() >= kMidCheck;
    bool check = k.checkAll || !ready || !passed || k.seen++ % kMidSpotCheck == kMidSpotCheck - 1;
    if (check) {
        // Run the game's step and compare what it decided with what midscan predicted.
        int32_t warn0 = list_size(at<Il2CppObject*>(scanner, kScVocalsWarn));
        bool res = orig_ChartStep(scanner, song, mi);
        k.game++;
        uint64_t gameTracks = at<uint64_t>(song, kSeTracks);
        bool gameLyrics = at<uint8_t>(song, kSeLyrics) != 0;
        bool warned = list_size(at<Il2CppObject*>(scanner, kScVocalsWarn)) != warn0;
        const bool sumWrong = mem && res && memcmp((uint8_t*)song + kSeChecksum, mem->md5, 16) != 0;
        if (sumWrong || gameTracks != tracks || gameLyrics != r.lyrics || warned != r.vocalsWarn || (tracks == 0 && res)) {
            if (!k.off.exchange(true)) {
                k.checked = 0; mid_check_save();
                if (mem) g_memBad = true;
                logf("native %s step self-check FAILED: game tracks %016llx lyrics %d warned %d result %d, FST %016llx lyrics %d; the game handles %s charts itself from now on",
                     k.name, (unsigned long long)gameTracks, gameLyrics, warned, res, (unsigned long long)tracks, r.lyrics, k.name);
            }
        } else if (!passed && ++k.checked == kMidCheck && !k.checkAll) {
            logf("native %s step self-check passed (%d charts)", k.name, kMidCheck);
        }
        return res;
    }

    // Native step: the same writes the game's step makes, in the same order.
    void* addMI = *(void**)(g_base + RVA_ListStringAddMI);
    if (r.vocalsWarn) {  // "lyrics that do not have matching vocal note events" (badsongs.txt)
        Il2CppObject* list = at<Il2CppObject*>(scanner, kScVocalsWarn);
        if (!list) return orig_ChartStep(scanner, song, mi);  // the game would throw here; let it
        game_ListAdd(list, at<Il2CppObject*>(song, kSeFolder), addMI);
        k.warned++;
    }
    *(uint64_t*)((uint8_t*)song + kSeTracks) = tracks;
    *(uint8_t*)((uint8_t*)song + kSeLyrics) = r.lyrics;
    if (tracks == 0) {
        Il2CppObject* list = at<Il2CppObject*>(scanner, kScNoInstruments);
        if (!list) return orig_ChartStep(scanner, song, mi);  // the game would throw here; let it
        game_ListAdd(list, at<Il2CppObject*>(song, kSeFolder), addMI);
        k.native++;
        return false;
    }
    bool ok;
    if (mem && at<Il2CppObject*>(song, kSeScores)) {  // what ComputeChecksum does with the chart's MD5
        Il2CppObject* scores = at<Il2CppObject*>(song, kSeScores);
        std::copy_n(mem->md5, 16, (uint8_t*)song + kSeChecksum);
        std::copy_n(mem->md5, 16, (uint8_t*)scores + kScoresChecksum);
        *(void**)((uint8_t*)song + kSeChecksumText) = nullptr;
        ahead->memCharts++;
        ok = true;
    } else {
        struct Guard { ~Guard() { t_sameAsPre = nullptr; t_samePre = nullptr; } } guard;
        t_sameAsPre = usePre ? got->arr : nullptr;
        t_samePre = usePre ? pre : nullptr;
        ok = game_ComputeChecksum(song, false, nullptr);
        if (ok && usePre && !g_memSumsOff &&
            (memcmp((uint8_t*)song + kSeChecksum, pre->md5, 16) != 0 || memcmp((uint8_t*)at<Il2CppObject*>(song, kSeScores) + kScoresChecksum, pre->md5, 16) != 0)) {
            g_memSumsOff = true;
            logf("remembered files: the game keeps checksums differently; charts are read as before");
        }
    }
    int allowDup = allow_duplicates();
    if (allowDup < 0) { logf("native chart step: duplicate setting unreadable; off"); g_mid.off = true; g_chart.off = true; return ok; }
    if (!allowDup) {
        void* lib = *(void**)(g_base + RVA_LibraryTypeInfo);
        if (lib && at<int32_t>(lib, 0xe0)) {
            uint8_t ck[16]; std::copy_n((const uint8_t*)song + kSeChecksum, 16, ck);
            Il2CppObject* other = nullptr;
            if (game_TryGetByChecksum(ck, &other, nullptr) && other &&
                game_ChecksumEquals((uint8_t*)other + kSeChecksum, (uint8_t*)song + kSeChecksum, nullptr) && other != song) {
                Il2CppObject* list = at<Il2CppObject*>(scanner, kScDuplicates);
                Il2CppString* s = game_Concat4(at<Il2CppString*>(other, kSeFolder), *(Il2CppString**)(g_base + RVA_StrOpenParen),
                                               at<Il2CppString*>(song, kSeFolder), *(Il2CppString**)(g_base + RVA_StrCloseParen), nullptr);
                if (list && s) { game_ListAdd(list, (Il2CppObject*)s, addMI); k.dup++; }
            }
        }
    }
    k.native++;
    return ok;
}

// ---------------------------------------------------------------- scan timing (log only)
static void hk_ScanLoop(Il2CppObject* self, void* mi) {
    SnapBusy busy;
    uint64_t f0 = g_fast, s0 = g_slow, p0 = g_poolNonEmpty, m0 = g_md5Fast, g0 = g_getFast, o0 = g_getOrig;
    ULONGLONG t0 = GetTickCount64();
    struct Guard { ~Guard() { t_inScanLoop = false; t_snapWanted = false; pf_stop(); keep_for_write(); snap_free(); } } guard;
    uint64_t sl0 = g_snapListHits;
    uint64_t n0[2] = {g_mid.native, g_chart.native}, ga0[2] = {g_mid.game, g_chart.game}, u0[2] = {g_mid.unsure, g_chart.unsure}, d0[2] = {g_mid.dup, g_chart.dup}, w0[2] = {g_mid.warned, g_chart.warned}, pa0[2] = {g_mid.pre, g_chart.pre};
    t_inScanLoop = true;
    same_loop();
    orig_ScanLoop(self, mi);
    if (orig_ChartStep) mid_check_save();
    if (orig_ChartStep) {
        NativeStep* ks[2] = {&g_mid, &g_chart};
        for (int i = 0; i < 2; i++) {
            NativeStep& k = *ks[i];
            if (k.envOff) continue;
            logf("native %s step: %llu charts native (%llu read ahead; %llu duplicates, %llu vocals warnings reported), %llu run by the game for the self-check, %llu left to the game (%s)%s", k.name,
                 (unsigned long long)(k.native - n0[i]), (unsigned long long)(k.pre - pa0[i]), (unsigned long long)(k.dup - d0[i]), (unsigned long long)(k.warned - w0[i]), (unsigned long long)(k.game - ga0[i]), (unsigned long long)(k.unsure - u0[i]),
                 i == 0 ? "unusual file or vocals" : "unusual file", k.off ? "; native path is OFF" : "");
        }
    }
    logf("song entry attribute checks answered from the snapshot: %llu", (unsigned long long)g_getAttrsHits.exchange(0));
    logf("full scan loop: %.1f s, pooled objects made fast %llu, via Activator %llu, non-empty pool lookups %llu, native MD5 %llu",
         (GetTickCount64() - t0) / 1000.0, (unsigned long long)(g_fast - f0), (unsigned long long)(g_slow - s0),
         (unsigned long long)(g_poolNonEmpty - p0), (unsigned long long)(g_md5Fast - m0));
    logf("pool Get: fast path %llu, game's Get %llu", (unsigned long long)(g_getFast - g0), (unsigned long long)(g_getOrig - o0));
    logf("folder listings from the snapshot: %llu", (unsigned long long)(g_snapListHits - sl0));
    if (g_countTypes) log_type_counts("this scan");
}
