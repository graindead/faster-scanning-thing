// Faster Scanning Thing (FST): makes Clone Hero's full song scan faster without changing what it produces.
//
// Loads as winhttp.dll (every export forwards to the system copy), waits for
// GameAssembly.dll, checks it is the exact build this was written against
// (Clone Hero v1.1.0.6169), checks the bytes at every place it patches, and
// only then patches. Each speedup switches itself off if its code doesn't match.
//
// What it changes, all on the game's own scan thread, in the game's own order:
//   1. Object pool: new objects are made directly instead of through
//      Activator.CreateInstance (reflection); empty-pool lookups skip the lock;
//      the pool's Get has a fast path for the common "nothing to reuse" case.
//   2. Chart MD5: computed with Windows' BCrypt instead of the managed MD5.
//   3. File prefetch: a background thread reads song.ini and chart files a
//      little ahead of the scan; the game gets the same bytes from memory.
//   4. StartsWith<char>: the .chart parser's prefix checks skip the slow
//      shared-generic code path.
//   5. Song cache write: file timestamps are fetched in parallel just before
//      the game asks for them one by one.
//   6. Chart step for notes.mid: the few facts the game keeps from a MIDI chart
//      (difficulties per instrument, pro drums, lyrics) are read straight from
//      the bytes (midscan.h) instead of building every note object. Unusual
//      files go to the game; the first charts of each session are checked
//      against the game's own result.
// The song cache it produces is byte-for-byte the same as without the mod.

#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <share.h>
#include <intrin.h>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include "forwards.h"
#include "midscan.h"
#include "chartscan.h"

static const char* kVersion = "2.8.0";

// ---------------------------------------------------------------- build pin
// Clone Hero v1.1.0.6169-final GameAssembly.dll
static constexpr uint32_t kTimeDateStamp = 0x6b19ff4f;
static constexpr uint32_t kSizeOfImage = 0x456e000;

// In ObjectPool<object>.Get (RVA 0x1024f30): call System.Activator.CreateInstance<object>(MethodInfo*)
static constexpr uintptr_t RVA_PoolCreateCall = 0x101aa03;
static constexpr uintptr_t RVA_ActivatorCreate = 0x631590;
static constexpr uintptr_t RVA_ScanLoop = 0x38b350;  // full-scan folder loop, only used for the log line
static const uint8_t kScanLoopPrologue[7] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x48, 0x08};

// Per-thread pool (ObjectPool<T>.ThreadPool, shared <object> code):
//   +0x10 int max, +0x18 List<T> items, +0x20 object lock, +0x28 int count
// TryTake: lock; if count > 0 pop last. TrySteal: TryEnter lock; same.
// Both start with *out = null and return false when count is 0.
static constexpr uintptr_t RVA_PoolTryTake = 0xff0bf0;   // bool (ThreadPool*, T* out, MI*)
static constexpr uintptr_t RVA_PoolTrySteal = 0xff0640;  // bool (ThreadPool*, T* out, MI*)
static const uint8_t kTryTakePrologue[7] = {0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x5b, 0x18};
static const uint8_t kTryStealPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x10};
static constexpr size_t kPoolCount = 0x30;  // 6169 added an owner-thread field before it (was 0x28)

// In the chart-hash helper (RVA 0x20e1190: using var md5 = MD5.Create(); Set(md5.ComputeHash(data, 0, count))):
// call HashAlgorithm.ComputeHash(byte[], int, int) -> byte[]
static constexpr uintptr_t RVA_HashComputeCall = 0x21347f8;
static constexpr uintptr_t RVA_ComputeHash = 0x19c0c00;

// ---------------------------------------------------------------- il2cpp
struct Il2CppObject { void* klass; void* monitor; };
struct Il2CppArray { Il2CppObject obj; void* bounds; uintptr_t max_length; };
static constexpr size_t kArrayData = 0x20;
using CreateFn = Il2CppObject* (*)(void* mi);
using CtorFn = void (*)(Il2CppObject*, void* mi);
using ScanLoopFn = void (*)(Il2CppObject*, void*);

static struct {
    Il2CppObject* (*object_new)(void* klass);
    void* (*class_from_il2cpp_type)(void* type);
    void* (*class_get_method_from_name)(void* klass, const char* name, int argc);
    void* (*method_get_class)(void* method);
    bool (*class_is_abstract)(void* klass);
    bool (*class_is_valuetype)(void* klass);
    const char* (*class_get_name)(void* klass);
} il2cpp;

static uintptr_t g_base;
static CreateFn game_ActivatorCreate;
static ScanLoopFn orig_ScanLoop;
using PoolTakeFn = bool (*)(Il2CppObject*, Il2CppObject**, void*);
static PoolTakeFn orig_TryTake, orig_TrySteal;

// ---------------------------------------------------------------- logging
static FILE* g_log;
static std::mutex g_logMutex;
static void logf(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_logMutex);
    if (!g_log) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fprintf(g_log, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    // fmt is always a string literal written in this file, never outside data.
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);  // nosemgrep  Flawfinder: ignore
    fputc('\n', g_log); fflush(g_log);
}

// ---------------------------------------------------------------- readable names for the log
// Clone Hero's class names are obfuscated. These are readable names for the
// ones FST logs, for this game build only. DryWetMidi's event classes are
// exact (their own ToString text matches the library's source); names marked
// guessed were worked out from fields and usage. Log only: nothing else uses them.
static_assert(sizeof(u8"ʵ") == 3, "fst.cpp was saved in the wrong text encoding; the names below would never match");
struct ReadableName { const char* obfuscated; const char* name; bool guessed; };
static const ReadableName kReadableNames[] = {
    {u8"ʵʸʸʲˁˁʾʶʿʿʷ", "MidiEvent", false},
    {u8"ʶʶʺʷˀʵʽʺʾʶʸ", "ChannelEvent", false},
    {u8"ʶˁʳʶʽʳʸʺʾʾˀ", "NoteEvent", false},
    {u8"ʿʴʲʽʳʽʾʻʽʵʴ", "MetaEvent", false},
    {u8"ʻˁʸʴʹʿʺˁˁʸʶ", "BaseTextEvent", false},
    {u8"ʹʼʺʴʴʾʷʵʸˀʿ", "SysExEvent", false},
    {u8"ʶʹʿʷʸʿʼʵʷʴʾ", "NoteOnEvent", false},
    {u8"ʿʺʷʾʺʵˁʺʻʳʺ", "NoteOffEvent", false},
    {u8"ʲʹʾʲʵʹʽʳʸʸʿ", "ControlChangeEvent", false},
    {u8"ʲʿʲʴˀʵʺʷʶʾʺ", "NoteAftertouchEvent", false},
    {u8"ʹʼʵʹʺˁˀʲˀʵʷ", "ProgramChangeEvent", false},
    {u8"ʽʶˀʷʶʺʸʺˀʲʳ", "PitchBendEvent", false},
    {u8"ˀʺʸʳʺʺʾʴʽʶʸ", "ChannelAftertouchEvent", false},
    {u8"ʻʻʹʲʽʽʸˀʽʺˀ", "NormalSysExEvent", false},
    {u8"ˀʷʲʾʵʻʼʷʶʲʶ", "EscapeSysExEvent", false},
    {u8"ʲʵʸʻˀʸʹʻˁʿʶ", "TimeSignatureEvent", false},
    {u8"ʳʺʳʾʲʵˁʻʴʺʵ", "SequenceNumberEvent", false},
    {u8"ʳʽʲʻʸʶʽʳʺʷʴ", "PortPrefixEvent", false},
    {u8"ʴʴˀʽˁʹʳʺʽʻʼ", "UnknownMetaEvent", false},
    {u8"ʷʲʿʷʲʶʴʲʳʳʷ", "SetTempoEvent", false},
    {u8"ʹʷˁʷʻʴʿʼʷʻʾ", "EndOfTrackEvent", false},
    {u8"ʹˀʹʳʿˁˁʸʼʲʵ", "KeySignatureEvent", false},
    {u8"ʺʲʷʾʲʿʾʷʽʿʼ", "SequencerSpecificEvent", false},
    {u8"ˁʳʷʾʻʼˁʽʺʴʶ", "SmpteOffsetEvent", false},
    {u8"ˁʹʲʿʽʽʸʾʹʲʹ", "ChannelPrefixEvent", false},
    {u8"ʳˀʼʴʿʲʹʶʼʵʺ", "DeviceNameEvent", false},
    {u8"ʴʻʾʾˁʻʹˁˁʿʺ", "InstrumentNameEvent", false},
    {u8"ʶʾʶˁʿʾʲʼʳʶʵ", "CuePointEvent", false},
    {u8"ʷʼʲʷʷʳʲʺʳʾʵ", "LyricEvent", false},
    {u8"ʻʳˁʽʴʲʵʸˀʷʼ", "CopyrightNoticeEvent", false},
    {u8"ʿʺʺʲʵʾʻˁʿʹʵ", "ProgramNameEvent", false},
    {u8"ʿʼʼʵʳʺʿʲʷʶʾ", "MarkerEvent", false},
    {u8"ˀʾʴʽʲʺʹʲʼʶʳ", "SequenceTrackNameEvent", false},
    {u8"ˁʲʾʸʷʿʶʻʷʵʶ", "TextEvent", false},
    {u8"ʺʾʺˀʾʶʲʷʷʺʳ", "PhaseShiftSysexEvent", false},
    {u8"ʺʷʽʿʲʸˀʿʳʳʺ", "ChartObject", true},
    {u8"ʼʿʷʵʲʶʽʵʿʳʷ", "SustainedChartObject", true},
    {u8"ʾʳʿʽʸʸʷʾʼʴʿ", "Note", true},
    {u8"ʼʳʿʼʼʾʺʿʺʸʸ", "TempoChange", true},
    {u8"ʵʴʻʵʶʾʵʾʳʵʺ", "TimeSignatureChange", true},
    {u8"ʴʻʺʲʸʿʴʴʽˁˀ", "VenueEvent", true},
    {u8"ʶʿʺʴʻʽʶʽʺʼʺ", "Section", true},
    {u8"ʼʿʲˀʼˀʵʹʼʳʾ", "GlobalEvent", true},
    {u8"ʹʿʸʷʲʻˁʺʿʷʵ", "VocalsEvent", true},
    {u8"ʲˀʿʹʹʻʵʺʴʻʷ", "TrackEvent", true},
    {u8"ʲʵʺʹʿʵʹʷʿʲʻ", "DrumFill", true},
    {u8"ʳʷʸʽʳʹʶˁʺʳʿ", "Lane", true},
    {u8"ʵʷʳˁʶʺʼʲʵʴʴ", "Solo", true},
    {u8"ʷʲʷʴʹʸʲʲʿʹʾ", "VocalPhrase", true},
    {u8"ʸʵʵʾʿˀʺʽʲʾˁ", "StarPowerPhrase", true},
    {u8"ʷʿʽʽʵʻʶʹʼʼʺ", "ChartReadContext", true},
    {u8"ˁʽˀʻʿʿʳʸʵʴʵ", "ObjectPool<T>", true},
    {u8"ʺˀʹʻˀʾʸʻʾʽʺ", "SongScanner", true},
    {u8"ˁʴʻʹʵʶʲʺʸˁʾ", "FileCache", true},
    {"List`1", "List<T>", false},
};

static std::string readable_class_name(const char* n) {
    if (!n) return "?";
    for (const auto& r : kReadableNames)
        if (!strcmp(r.obfuscated, n)) return r.name;
    return n;
}

// ---------------------------------------------------------------- fast create
struct TypeInfo {
    void* klass = nullptr;  // null: always use Activator for this generic instance
    void* ctor = nullptr;   // MethodInfo* of klass's own parameterless .ctor
    CtorFn ctorPtr = nullptr;
};

static SRWLOCK g_typesLock = SRWLOCK_INIT;
static std::unordered_map<void*, TypeInfo> g_types;  // key: Activator.CreateInstance<T> MethodInfo*

struct TlsEntry { void* mi; TypeInfo info; };
static constexpr int kTlsSlots = 64;
static thread_local TlsEntry t_cache[kTlsSlots];

static std::atomic<uint64_t> g_fast{0}, g_slow{0};

// Activator.CreateInstance<T> reads typeof(T) from method->rgctx_data[0].
static void* type_arg_class(void* mi) {
    void** rgctx = *(void***)((uint8_t*)mi + 0x38);
    if (!rgctx || !rgctx[0]) return nullptr;
    return il2cpp.class_from_il2cpp_type(rgctx[0]);
}

static TypeInfo learn(void* mi, Il2CppObject* made) {
    TypeInfo ti;
    void* k = type_arg_class(mi);
    if (!k || !made || made->klass != k || il2cpp.class_is_abstract(k) || il2cpp.class_is_valuetype(k)) return ti;
    void* ctor = il2cpp.class_get_method_from_name(k, ".ctor", 0);
    if (!ctor || il2cpp.method_get_class(ctor) != k) return ti;
    auto ptr = *(CtorFn*)ctor;  // MethodInfo.methodPointer
    if (!ptr) return ti;
    ti.klass = k; ti.ctor = ctor; ti.ctorPtr = ptr;
    return ti;
}

static Il2CppObject* fast_create(void* mi) {
    TlsEntry& e = t_cache[((uintptr_t)mi >> 4) % kTlsSlots];
    if (e.mi != mi) {
        AcquireSRWLockShared(&g_typesLock);
        auto it = g_types.find(mi);
        bool known = it != g_types.end();
        TypeInfo ti = known ? it->second : TypeInfo{};
        ReleaseSRWLockShared(&g_typesLock);
        if (!known) {
            // First time for this type: let the game do it (runs the class's
            // static constructor, reports errors the normal way), then learn.
            Il2CppObject* o = game_ActivatorCreate(mi);
            ti = learn(mi, o);
            AcquireSRWLockExclusive(&g_typesLock);
            g_types.emplace(mi, ti);
            ReleaseSRWLockExclusive(&g_typesLock);
            const char* n = il2cpp.class_get_name && o ? il2cpp.class_get_name(o->klass) : "?";
            logf("pool type %s: %s", readable_class_name(n).c_str(), ti.klass ? "fast" : "left to Activator");
            e.mi = mi; e.info = ti;
            g_slow++;
            return o;
        }
        e.mi = mi; e.info = ti;
    }
    if (!e.info.klass) { g_slow++; return game_ActivatorCreate(mi); }
    Il2CppObject* o = il2cpp.object_new(e.info.klass);
    e.info.ctorPtr(o, e.info.ctor);
    g_fast.store(g_fast.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);  // log-only count, no lock prefix
    return o;
}

// ---------------------------------------------------------------- pool Get fast path
// ObjectPool<T>.Get (shared <object> code, RVA 0x1024f30), from its disassembly:
//   if (Volatile.Read(disposed@0x38)) throw ObjectDisposedException
//   own = threadLocal@0x10 .Value
//   if (own.TryTake(out x)) return x
//   pools = pools@0x18
//   if (pools.Length > 1) {
//     i = Interlocked.Increment(ref s_next) % pools.Length
//     v = pools[i]; if (v == threadLocal.Value) v = pools[(i + 1) % pools.Length]
//     if (v.TrySteal(out x)) return x
//   }
//   return Activator.CreateInstance<T>()
// The fast path below handles only the common case where both pools are
// empty: it advances s_next exactly as the game would, then creates the
// object. Anything else (non-empty pool, disposed, nulls, counter near
// overflow, class not initialised) runs the game's own Get.
static constexpr uintptr_t RVA_PoolGet = 0x101a890;
static const uint8_t kPoolGetPrologue[8] = {0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xec, 0x20};
using PoolGetFn = Il2CppObject* (*)(Il2CppObject*, void*);
using TlGetFn = Il2CppObject* (*)(Il2CppObject*, void*);
static PoolGetFn orig_PoolGet;
static TlGetFn game_TlGetValue;
static uint32_t (*p_gchandle_new)(Il2CppObject*, bool);
static constexpr uintptr_t RVA_TlGetValue = 0xb1ace0;

struct OwnEntry { Il2CppObject* outer; Il2CppObject* inner; };
static thread_local OwnEntry t_own[64];
static SRWLOCK g_pinLock = SRWLOCK_INIT;
static std::unordered_map<Il2CppObject*, uint32_t> g_pinned;  // outer pools kept alive so cached addresses stay valid
static std::atomic<uint64_t> g_getFast{0}, g_getOrig{0};

template <class T> static inline T at(const void* p, size_t off) { return *static_cast<const T*>(static_cast<const void*>((const uint8_t*)p + off)); }

// Debug only (FST_COUNT_TYPES=1): count how many objects of each class the
// game takes from its pools during a full scan, logged when the scan ends.
// Used to work out what the game's obfuscated chart classes are.
static const bool g_countTypes = [] { wchar_t v[4]; return GetEnvironmentVariableW(L"FST_COUNT_TYPES", v, 4) != 0; }();
static std::mutex g_countMu;
static std::unordered_map<void*, uint64_t> g_typeCounts;

static void log_type_counts(const char* when);
static DWORD WINAPI count_logger(void*) {
    for (;;) { Sleep(5000); log_type_counts("last 5 s"); }
}

static void count_pool_get(void* mi) {
    void** rgctx = at<void**>(at<void*>(mi, 0x20), 0xc0);
    void* k = rgctx && rgctx[0x90 / 8] ? type_arg_class(rgctx[0x90 / 8]) : nullptr;
    std::lock_guard<std::mutex> lk(g_countMu);
    g_typeCounts[k]++;
}

static void log_type_counts(const char* when) {
    std::unordered_map<void*, uint64_t> snap;
    { std::lock_guard<std::mutex> lk(g_countMu); snap.swap(g_typeCounts); }
    if (snap.empty()) return;
    logf("pool counts (%s):", when);
    for (auto& kv : snap) {
        const char* n = kv.first && il2cpp.class_get_name ? il2cpp.class_get_name(kv.first) : "?";
        logf("count %8llu  %s", (unsigned long long)kv.second, readable_class_name(n).c_str());
    }
}

static Il2CppObject* hk_PoolGet(Il2CppObject* outer, void* mi) {
    if (g_countTypes && mi) count_pool_get(mi);
    if (!outer || at<volatile uint8_t>(outer, 0x38)) goto slow;
    {
        void** rgctx = at<void**>(at<void*>(mi, 0x20), 0xc0);
        OwnEntry& e = t_own[((uintptr_t)outer >> 4) & 63];
        Il2CppObject* own;
        if (e.outer == outer) {
            own = e.inner;
        } else {
            Il2CppObject* tl = at<Il2CppObject*>(outer, 0x10);
            if (!tl) goto slow;
            own = game_TlGetValue(tl, rgctx[0x30 / 8]);
            if (!own) goto slow;
            AcquireSRWLockShared(&g_pinLock);
            bool pinned = g_pinned.count(outer) != 0;
            ReleaseSRWLockShared(&g_pinLock);
            if (!pinned) {
                AcquireSRWLockExclusive(&g_pinLock);
                if (!g_pinned.count(outer)) g_pinned.emplace(outer, p_gchandle_new(outer, false));
                ReleaseSRWLockExclusive(&g_pinLock);
            }
            e.outer = outer; e.inner = own;
        }
        if (at<volatile int32_t>(own, kPoolCount) > 0) goto slow;
        Il2CppArray* pools = at<Il2CppArray*>(outer, 0x18);
        if (!pools) goto slow;
        int32_t len = (int32_t)pools->max_length;
        if (len > 1) {
            void* cls = at<void*>(at<void*>(at<void*>(rgctx[0x88 / 8], 0x20), 0xc0), 0x20);
            if (!cls || !(at<uint8_t>(cls, 0x135) & 1)) goto slow;
            volatile LONG* next = at<volatile LONG*>(cls, 0xb8);
            if (!next) goto slow;
            auto** slots = (Il2CppObject**)((uint8_t*)pools + kArrayData);
            for (;;) {
                LONG c = *next;
                if (c < 0 || c >= 0x7fff0000) goto slow;
                int32_t i = (int32_t)((c + 1) % len);
                Il2CppObject* v = slots[i];
                if (v == own) v = slots[(i + 1) % len];
                if (!v || at<volatile int32_t>(v, kPoolCount) > 0) goto slow;
                if (InterlockedCompareExchange(next, c + 1, c) == c) break;
            }
        }
        g_getFast.store(g_getFast.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        return fast_create(rgctx[0x90 / 8]);
    }
slow:
    g_getOrig.fetch_add(1, std::memory_order_relaxed);
    return orig_PoolGet(outer, mi);
}

// ---------------------------------------------------------------- empty-pool shortcut
// Reading count == 0 without the lock gives the same answer the locked check
// would have given at that instant (an aligned int read is atomic on x64), so
// skipping the lock when the pool is empty is just an earlier interleaving.
// Non-empty pools go through the game's own locked code.
static std::atomic<uint64_t> g_poolNonEmpty{0};
static bool hk_TryTake(Il2CppObject* self, Il2CppObject** out, void* mi) {
    if (self && *(volatile int32_t*)((uint8_t*)self + kPoolCount) <= 0) { *out = nullptr; return false; }
    g_poolNonEmpty.fetch_add(1, std::memory_order_relaxed);
    return orig_TryTake(self, out, mi);
}
static bool hk_TrySteal(Il2CppObject* self, Il2CppObject** out, void* mi) {
    if (self && *(volatile int32_t*)((uint8_t*)self + kPoolCount) <= 0) { *out = nullptr; return false; }
    g_poolNonEmpty.fetch_add(1, std::memory_order_relaxed);
    return orig_TrySteal(self, out, mi);
}

#include "fst_prefetch.h"

// ---------------------------------------------------------------- StartsWith<char>
// The .chart parser calls MemoryExtensions.StartsWith<char>(ReadOnlySpan<char>,
// ReadOnlySpan<char>), which in this build runs the fully shared generic body
// (RVA 0x2c79f60). For char that body is: IsTypeComparableAsBytes<char> (true,
// size 2) -> value.Length > span.Length ? false : SequenceEqual(bytes, value.Length * 2).
// We do that compare directly when the call is for StartsWith<char> (its
// MethodInfo is in the metadata slot at RVA 0x3d22bf8); any other
// instantiation goes to the original.
struct SpanArg { const uint8_t* ptr; int32_t len; int32_t pad; };
static constexpr uintptr_t RVA_SharedStartsWith = 0x2c62d90;
static constexpr uintptr_t RVA_StartsWithCharMI = 0x3d18eb8;
static const uint8_t kSharedStartsWithPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x10};
using StartsWithFn = bool (*)(SpanArg*, SpanArg*, void*);
static StartsWithFn orig_StartsWith;
static void* volatile* g_startsWithCharMI;
static bool hk_StartsWith(SpanArg* span, SpanArg* value, void* mi) {
    if (mi && mi == *g_startsWithCharMI) {
        if (value->len > span->len) return false;
        return memcmp(span->ptr, value->ptr, (size_t)value->len * 2) == 0;
    }
    return orig_StartsWith(span, value, mi);
}

// ---------------------------------------------------------------- song cache write: parallel stat
// After a scan the game writes songcache.bin (RVA 0xc97b0). For every entry
// in its song list it makes FileInfo(IniPath) and FileInfo(ChartPath), checks
// Exists and reads LastWriteTime -- two GetFileAttributesEx calls per song,
// one after another. Nothing writes song files during this step, so we fetch
// all those attributes in parallel right before it starts and answer
// FileSystem.FillAttributeInfo (RVA 0x1b03590) from them while it runs.
// Paths we didn't stat successfully go to the game's own code.
static constexpr uintptr_t RVA_WriteCache = 0x38a3a0;           // void (Scanner*, MI*)
static const uint8_t kWriteCachePrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x08};
static constexpr uintptr_t RVA_FillAttributeInfo = 0x1afa380;  // int (string, WIN32_FILE_ATTRIBUTE_DATA*, bool, MI*)
static const uint8_t kFillAttrPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x20};
static constexpr uintptr_t RVA_SongListOwnerTypeInfo = 0x3cabc38;  // class whose static field 0 is List<SongEntry>
static constexpr uintptr_t RVA_GetIniPath = 0x163cd0;
static constexpr uintptr_t RVA_GetChartPath = 0x163840;
using WriteCacheFn = void (*)(Il2CppObject*, void*);
using FillAttrFn = int32_t (*)(Il2CppString*, WIN32_FILE_ATTRIBUTE_DATA*, bool, void*);
using PathGetterFn = Il2CppString* (*)(Il2CppObject*, void*);
static WriteCacheFn orig_WriteCache;
static FillAttrFn orig_FillAttr;
static PathGetterFn game_GetIniPath, game_GetChartPath;
static thread_local std::unordered_map<std::u16string, WIN32_FILE_ATTRIBUTE_DATA>* t_attrs;  // only set on the writing thread
static thread_local bool t_inWriteCache = false;
static std::atomic<uint64_t> g_attrHits{0}, g_attrMiss{0};

static std::u16string attr_key(const char16_t* s, size_t n) {
    while (n > 3 && (s[n - 1] == u'\\' || s[n - 1] == u'/')) n--;  // FillAttributeInfo trims a trailing separator
    return pf_key(s, n);
}

static int collect_paths(Il2CppArray* items, int32_t size, std::vector<std::u16string>& out) {
    __try {
        auto** e = (Il2CppObject**)((uint8_t*)items + kArrayData);
        for (int32_t i = 0; i < size; i++) {
            if (!e[i]) continue;
            Il2CppString* a = game_GetIniPath(e[i], nullptr);
            Il2CppString* b = game_GetChartPath(e[i], nullptr);
            if (a) out.emplace_back(a->chars, (size_t)a->length);
            if (b) out.emplace_back(b->chars, (size_t)b->length);
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

#include "fst_names.h"
#include "fst_samecache.h"

static void hk_WriteCache(Il2CppObject* self, void* mi) {
    SnapBusy busy;
    std::unordered_map<std::u16string, WIN32_FILE_ATTRIBUTE_DATA> attrs;
    void* cls = *(void**)(g_base + RVA_SongListOwnerTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    Il2CppObject* list = statics ? *(Il2CppObject**)statics : nullptr;
    Il2CppArray* items = list ? at<Il2CppArray*>(list, 0x10) : nullptr;
    int32_t size = list ? at<int32_t>(list, 0x18) : 0;
    std::vector<std::u16string> paths;
    if (items && size > 0 && (uintptr_t)size <= items->max_length) drop_repeated_names(items, size);
    bool wroteInis;
    {
        WriteHint* h = g_writeHint.load();
        std::lock_guard<std::mutex> lk(g_writtenMu);
        wroteInis = !h || !h->allButWritten || !h->written.empty() || !g_written.empty();  // no hint: not known
    }
    std::vector<uint8_t> was;
    const SaveCache plan = same_plan(self, wroteInis, was);
    if (plan == SaveCache::kSkip) { delete g_writeHint.exchange(nullptr); return; }
    if (items && size > 0 && (uintptr_t)size <= items->max_length && collect_paths(items, size, paths)) {
        ULONGLONG t0 = GetTickCount64();
        std::vector<WIN32_FILE_ATTRIBUTE_DATA> data(paths.size());
        std::vector<uint8_t> ok(paths.size());
        // Times kept from the scan's snapshot for folders taken from the song cache (WriteHint);
        // everything else is asked of the OS, on several threads.
        std::unique_ptr<WriteHint> hint(g_writeHint.exchange(nullptr));
        if (hint && (g_writeHintOff || GetTickCount64() - hint->at > 30000)) hint.reset();
        {   // the game also writes some song.ini files between the scan loop and here (songs whose song.ini changed)
            std::lock_guard<std::mutex> lk(g_writtenMu);
            if (hint) hint->written.insert(g_written.begin(), g_written.end());
            g_written.clear();
        }
        std::vector<size_t> ask;
        ask.reserve(hint ? 4096 : paths.size());
        size_t fromSnap = 0;
        for (size_t j = 0; j < paths.size(); j++) {
            if (hint && paths[j].size() < MAX_PATH) {  // longer paths: whatever the game's own lookup does
                std::u16string k = attr_key(paths[j].data(), paths[j].size());
                size_t slash = k.rfind(u'\\');
                if (slash != std::u16string::npos && hint->qualifies(k.substr(0, slash))) {
                    const SnapEnt* e = hint->tree.entry(k);
                    if (e && !e->is_dir()) { data[j] = e->data; ok[j] = 2; fromSnap++; continue; }
                }
            }
            ask.push_back(j);
        }
        // Self-check: the first 300 answers taken from the snapshot (per game session) are
        // also asked of the OS; any difference asks the OS for everything from then on.
        if (fromSnap && g_writeHintChecked.load() < kSnapAttrChecks) {
            for (size_t j = 0; j < paths.size() && g_writeHintChecked.load() < kSnapAttrChecks; j++) {
                if (ok[j] != 2) continue;
                int c = ++g_writeHintChecked;
                WIN32_FILE_ATTRIBUTE_DATA real;
                const WIN32_FILE_ATTRIBUTE_DATA& m = data[j];
                std::u16string op = os_path(paths[j]);  // long-path form: some song paths are longer than MAX_PATH
                bool same = GetFileAttributesExW((LPCWSTR)op.c_str(), GetFileExInfoStandard, &real) &&
                            real.dwFileAttributes == m.dwFileAttributes && real.nFileSizeHigh == m.nFileSizeHigh &&
                            real.nFileSizeLow == m.nFileSizeLow &&
                            memcmp(&real.ftLastWriteTime, &m.ftLastWriteTime, sizeof(FILETIME)) == 0 &&
                            memcmp(&real.ftCreationTime, &m.ftCreationTime, sizeof(FILETIME)) == 0;
                if (!same) {
                    g_writeHintOff = true;
                    logf("song cache write: snapshot times self-check FAILED; asking the OS for every file from now on");
                    ask.clear();
                    for (size_t i = 0; i < paths.size(); i++) ask.push_back(i);
                    fromSnap = 0;
                    break;
                }
                if (c == kSnapAttrChecks) logf("song cache write: snapshot times self-check passed (%d files)", kSnapAttrChecks);
            }
        }
        std::atomic<size_t> next{0};
        auto work = [&] {
            for (size_t i; (i = next.fetch_add(64)) < ask.size();)
                for (size_t q = i; q < i + 64 && q < ask.size(); q++) {
                    size_t j = ask[q];
                    ok[j] = GetFileAttributesExW((LPCWSTR)paths[j].c_str(), GetFileExInfoStandard, &data[j]) != 0;
                }
        };
        unsigned n = std::max(2u, std::min(8u, std::thread::hardware_concurrency() / 2));
        n = std::min(n, (unsigned)(ask.size() / 64 + 1));
        std::vector<std::thread> ths;
        for (unsigned i = 0; i < n; i++) ths.emplace_back(work);
        for (auto& t : ths) t.join();
        attrs.reserve(paths.size());
        for (size_t i = 0; i < paths.size(); i++)
            if (ok[i]) attrs.emplace(attr_key(paths[i].data(), paths[i].size()), data[i]);
        logf("song cache write: pre-stat %zu paths (%zu ok; %zu from the scan's snapshot, %zu asked of the OS) in %.2f s",
             paths.size(), attrs.size(), fromSnap, ask.size(), (GetTickCount64() - t0) / 1000.0);
    }
    uint64_t h0 = g_attrHits, m0 = g_attrMiss;
    struct Guard { ~Guard() { t_inWriteCache = false; t_attrs = nullptr; } } guard;
    t_attrs = attrs.empty() ? nullptr : &attrs;
    t_inWriteCache = true;
    orig_WriteCache(self, mi);
    if (plan == SaveCache::kCompare) same_compare(self, was);
    logf("song cache write: attributes served %llu, asked the OS %llu",
         (unsigned long long)(g_attrHits - h0), (unsigned long long)(g_attrMiss - m0));
}

static int32_t hk_FillAttr(Il2CppString* path, WIN32_FILE_ATTRIBUTE_DATA* data, bool errOnNotFound, void* mi) {
    if (!t_inWriteCache && snap_answer_attr(path, data)) return 0;
    if (t_inWriteCache && t_attrs && path && data) {
        auto it = t_attrs->find(attr_key(path->chars, (size_t)path->length));
        if (it != t_attrs->end()) { *data = it->second; g_attrHits++; return 0; }
        g_attrMiss++;
    }
    return orig_FillAttr(path, data, errOnNotFound, mi);
}

#include "fst_rescan.h"

// ---------------------------------------------------------------- debug: online message log
// FST_NET_LOG=1 logs every online message the game sends (by type) and every
// message type the receive dispatcher handles. For working out the lobby
// song-list exchange; off unless that variable is set.
static const char* const kMsgTypes[] = {
    "None", "Chat", "Profile", "Connect", "PeerDisconnect", "SceneChange", "DisconnectRequest",
    "Checksum", "AvailableSongs", "ClientHashes", "ReadyStatus", "GameMode", "Latency",
    "SpectatorCount", "INISync", "HostMigration", "SceneStatus", "MatchSettings", "SongRequest",
    "AddSong", "RemoveSong", "MenuMovement", "GameplayUpdate", "Stats", "NextSong", "Solo",
    "ChangeTeam", "FirstMiss", "EndSetlist"};
static const char* msg_type_name(unsigned t) { return t < sizeof kMsgTypes / sizeof *kMsgTypes ? kMsgTypes[t] : "?"; }
static const bool g_netLog = [] { wchar_t v[4]; return GetEnvironmentVariableW(L"FST_NET_LOG", v, 4) != 0; }();

using Pass6Fn = void* (*)(void*, void*, void*, void*, void*, void*);
using Pass3Fn = void* (*)(void*, void*, void*);
struct NetSendHook { uintptr_t rva; uint8_t len; const char* what; Pass6Fn orig; };
static NetSendHook g_sendHooks[4] = {
    {0x358e0, 6, "send to peer", nullptr}, {0x35410, 6, "send to all except", nullptr},
    {0x35c40, 6, "send", nullptr}, {0x35d70, 5, "send (2)", nullptr}};
struct NetRecvHook { uintptr_t rva; const char* what; Pass3Fn orig; };
static NetRecvHook g_recvHooks[5] = {
    {0x191e0, "handler lookup", nullptr}, {0x18f60, "dispatch A", nullptr}, {0, "dispatch B", nullptr},  // 0: not mapped to this build
    {0x19650, "dispatch C", nullptr}, {0, "dispatch D", nullptr}};
static std::mutex g_netMu;
static std::string g_netLast;
static int g_netRepeat = 0;

static void net_log_line(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_netMu);
    if (line == g_netLast) { g_netRepeat++; return; }
    if (g_netRepeat) logf("net   (previous line x%d more)", g_netRepeat);
    g_netRepeat = 0; g_netLast = line;
    logf("net %s", line.c_str());
}

// Message classes are obfuscated, and each has several decoy "type" methods; the real
// one is its interface slot 5. This table is what slot 5 returns for each class (this build).
struct MsgClassType { const char* cls; int type; };
static const MsgClassType kMsgClassTypes[] = {
    {u8"ʾʼʸʻˀˀʲˀʹʵˀ", 27},
    {u8"ˁʹʽʻʼʷʸʻˀʲʽ", 2},
    {u8"ˀˁʲʳʸʷʲʳˀʿʽ", 22},
    {u8"ʻʴʻʵʲʵʴʹʷˀʺ", 14},
    {u8"ʾʳʺʽˁʽʻʶʽʶʵ", 7},
    {u8"ʼʶʻʹʾʷʻʷʾˁʸ", 25},
    {u8"ʽʲʻˁʿʾˁʸʵʲʼ", 18},
    {u8"ʾʹˁʹʲʸʸʶʴʺʺ", 12},
    {u8"ʶʿʷʳʾʳʶʸʻʵʽ", 24},
    {u8"ʵʹʿʸˀʸʺʽʲʻʳ", 1},
    {u8"ʴʶʴʲʽʹʲʿʵʲʸ", 26},
    {u8"ʴʺʼʹʸʳˁˁˁˁʲ", 17},
    {u8"ʹʺʿʳʽʷʺʳʹˀʼ", 16},
    {u8"ʴʺʻʿʽʻʵʲʷʴʳ", 13},
    {u8"ʹʷʻʺʻʴˁʷʿʷʼ", 20},
    {u8"ʻʺʳˁʹʲʴʻˁʵˀ", 28},
    {u8"ʾʼˁʷʺʵʳʺʵʽˁ", 23},
    {u8"ʻʾʵʵʷʹʸʹʼʷʼ", 9},
    {u8"ʵʴˀʵʺʿʹʿʾʺʸ", 19},
    {u8"ʶʺʵˀʴʴʺʻʷʾʻ", 6},
    {u8"ʻʼʻʷʳʴˁʳʽˁʳ", 3},
    {u8"ʿʹʴʺʹʻʴʽʴʿʿ", 5},
    {u8"ʷʶʼʽʼʴˁʿʷʷʾ", 4},
    {u8"ʵʷʳʹʶʾʳʴʺʶˀ", 21},
    {u8"ʽˁʲʽʵʸʶʽʹˁʶ", 10},
    {u8"ʽˀʸˁʹʿˀʳʿʶʾ", 11},
    {u8"ʸʳʻʵˁʵʼʿʷʷˁ", 8},
    {u8"ʵʻʸˀˁʹʻʿʹʽʹ", 15},
};
static int msg_type_of(Il2CppObject* msg) {
    if (!msg || !il2cpp.class_get_name) return -1;
    const char* n = il2cpp.class_get_name(msg->klass);
    for (const auto& r : kMsgClassTypes) if (n && !strcmp(n, r.cls)) return r.type;
    return -1;
}

template <int I> static void* hk_NetSend(void* self, void* msg, void* a, void* b, void* c, void* d) {
    int t = msg_type_of((Il2CppObject*)msg);
    const char* cls = il2cpp.class_get_name ? il2cpp.class_get_name(((Il2CppObject*)msg)->klass) : "?";
    char from[32]; snprintf(from, sizeof from, " from GA+%llx", (unsigned long long)((uintptr_t)_ReturnAddress() - g_base));
    net_log_line(std::string(g_sendHooks[I].what) + ": " + (t >= 0 ? msg_type_name((unsigned)t) : readable_class_name(cls)) + from);
    return g_sendHooks[I].orig(self, msg, a, b, c, d);
}

// ---------------------------------------------------------------- on/off switches
// In FST.ini, 1 or 0. They are read as the game starts, and again whenever the file changes
// (settings_thread), so each of them can be switched while the game runs.
// The environment variables from before still turn theirs off too, for good.
static wchar_t g_iniPath[MAX_PATH];

struct Option {
    const wchar_t *section, *key, *env;
    bool unless_set;
    std::atomic<bool> on{false};

    bool env_off() const {
        wchar_t v[4];
        return env && GetEnvironmentVariableW(env, v, 4) && v[0] == L'0';
    }
    // True when it wasn't so before.
    bool refresh() {
        const bool now = !env_off() && GetPrivateProfileIntW(section, key, unless_set, g_iniPath) != 0;
        return on.exchange(now) != now;
    }
    explicit operator bool() const { return on.load(std::memory_order_relaxed); }
};
static Option g_listMouse{L"serverlist", L"mouse", nullptr, true};
static Option g_menuMouse{L"options", L"menu_mouse", nullptr, false};
static Option g_escapePause{L"options", L"escape_pause", nullptr, true};
static Option g_playHistory{L"options", L"play_history", L"FST_PLAYS", true};
static Option g_longPaths{L"options", L"long_paths", L"FST_LONGPATHS", true};
static Option g_backgroundCap{L"options", L"background_cap", nullptr, true};
static Option g_fastScans{L"options", L"fast_scans", nullptr, false};
static bool fast_scans() { return bool(g_fastScans); }
static Option* const kOptions[] = {&g_listMouse, &g_menuMouse, &g_escapePause, &g_playHistory, &g_longPaths, &g_backgroundCap, &g_fastScans};

// ---------------------------------------------------------------- background frame cap
// The game's frame-rate setup (GlobalVariables method at RVA 0x3a1340) sets
// vSyncCount from the vsync setting OR its argument; with vsync on it sets
// targetFrameRate = -1 (unlimited) and relies on vsync to cap. Losing focus in
// a song pauses the game and calls it with true (vsync forced on). Once the
// game is alt-tabbed (minimised in fullscreen) vsync no longer waits, so it
// renders as fast as the GPU allows. While the window isn't the active window
// and a menu is up (the pause menu included), FST turns vsync off and caps
// targetFrameRate at 60 fps (or the monitor's refresh rate if lower). On return it re-runs the
// game's own setup with the same argument the game used, restoring its state.
// FST_BACKGROUND_FPS=<n> picks another cap; 0, or background_cap=0 in FST.ini, turns this off.
static constexpr uintptr_t RVA_ApplyFrameRate = 0x1191b0;     // void (GlobalVariables*, bool forceVsync, MI*)
static constexpr uintptr_t RVA_SetVSyncCount = 0x2883b60;     // void (int, MI*)
static constexpr uintptr_t RVA_GetVSyncCount = 0x2883af0;     // int (MI*)
static constexpr uintptr_t RVA_SetTargetFrameRate = 0x2870b80; // void (int, MI*)
using ApplyFrameRateFn = void (*)(Il2CppObject*, bool, void*);
using SetIntFn = void (*)(int32_t, void*);
using GetIntFn = int32_t (*)(void*);
static ApplyFrameRateFn game_ApplyFrameRate;
static SetIntFn game_SetVSyncCount, game_SetTargetFrameRate;
static GetIntFn game_GetVSyncCount;
static int g_bgFps = -1;        // -1 = not worked out yet, 0 = off (FST_BACKGROUND_FPS=0)
static bool g_bgCapped = false;
static bool g_bgSavedVsync = false;

static int background_fps() {
    if (g_bgFps >= 0) return g_bgFps;
    wchar_t v[16];
    if (GetEnvironmentVariableW(L"FST_BACKGROUND_FPS", v, 16)) {
        g_bgFps = std::max(0, _wtoi(v));
    } else {
        // 60, or the monitor's refresh rate if that's lower: smooth enough for window capture
        DEVMODEW dm{}; dm.dmSize = sizeof dm;
        int hz = EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) ? (int)dm.dmDisplayFrequency : 60;
        g_bgFps = (hz >= 30 && hz < 60) ? hz : 60;
    }
    logf("background frame cap: %d fps%s", g_bgFps, g_bgFps ? "" : " (off)");
    return g_bgFps;
}

static void background_frame_cap() {
    if (!game_ApplyFrameRate) return;
    const bool cap = g_backgroundCap && background_fps() != 0;
    if (!cap && !g_bgCapped) return;
    if (cap && !window_is_ours()) {
        int v = game_GetVSyncCount(nullptr);
        if (!g_bgCapped || v > 0) {
            if (!g_bgCapped) g_bgSavedVsync = v > 0;
            else g_bgSavedVsync = true;   // the game turned vsync back on while we were capping
            game_SetVSyncCount(0, nullptr);
            if (!g_bgCapped) logf("window inactive: capping at %d fps", g_bgFps);
            g_bgCapped = true;
        }
        game_SetTargetFrameRate(g_bgFps, nullptr);
    } else if (g_bgCapped) {  // active again, or the cap was just switched off
        g_bgCapped = false;
        void* cls = *(void**)(g_base + RVA_GlobalVariablesTypeInfo);
        void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
        Il2CppObject* gv = statics ? at<Il2CppObject*>(statics, 0x8) : nullptr;
        if (gv) game_ApplyFrameRate(gv, g_bgSavedVsync, nullptr);
        logf("background frame cap lifted: game's frame settings restored (vsync forced: %s)", g_bgSavedVsync ? "yes" : "no");
    }
}

static void highways_follow_lobby(bool online, Il2CppObject* menu);  // fst_highways.h
static void server_list_mouse(Il2CppObject* menu);                   // fst_serverlist.h
static void menu_mouse(Il2CppObject* menu);                          // fst_menumouse.h

static void hk_MenuUpdate(Il2CppObject* self, void* mi) {
    ULONGLONG now = GetTickCount64();
    bool down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (down && !g_f9Down && window_is_ours()) g_f9PendingAt = now;
    if (g_testF9At && now >= g_testF9At) { g_testF9At = 0; g_f9PendingAt = now; logf("F9 (test trigger)"); }
    g_f9Down = down;
    if (g_f9PendingAt) {
        if (is_scan_menu(self)) { g_f9PendingAt = 0; try_hotkey_scan(false); }
        else if (now - g_f9PendingAt > 250) {
            g_f9PendingAt = 0;
            bool online = online_client() != nullptr;
            refuse(false, online ? "ignored (online, F9 only works in the lobby)" : "ignored (not on the main menu or song select)",
                   online ? "Go to the lobby screen" : "Go to the main menu or song select");
        }
    }
    g_lastSeenOnline.store(online_client() != nullptr, std::memory_order_relaxed);
    if (ULONGLONG req = g_requestAt.load()) {
        // Same rules as F9 (minus window focus). The request thread refuses it if no menu frame takes it.
        if (is_scan_menu(self)) { if (g_requestAt.compare_exchange_strong(req, 0)) try_hotkey_scan(true); }
        else if (now - req > 250 && g_requestAt.compare_exchange_strong(req, 0)) {
            bool online = online_client() != nullptr;
            refuse(true, online ? "ignored (online, F9 only works in the lobby)" : "ignored (not on the main menu or song select)",
                   online ? "Go to the lobby screen" : "Go to the main menu or song select");
        }
    }
    if (g_scanStartedAt) {
        Il2CppObject* ss = find_song_scan();
        bool running = ss && at<uint8_t>(ss, kSsIsScanning);
        if (running) g_scanSeenRunning = true;
        // Not finished until the flag has been seen set (or 5 s passed without it)
        else if (g_scanSeenRunning || now - g_scanStartedAt > 5000) {
            double secs = (now - g_scanStartedAt) / 1000.0;
            g_scanStartedAt = 0;
            logf("F9: scan finished after %.1f s", secs);
            write_status("done", "", secs, g_scanFromRequest);
        }
    }
    orig_MenuUpdate(self, mi);
    if (g_refreshPending) refresh_song_select_if_done(self);
    if (g_onlineScanPending) {
        Il2CppObject* ss = find_song_scan();
        if (ss && !at<uint8_t>(ss, kSsIsScanning) && online_resend_checksum()) g_onlineScanPending = false;
    }
    sync_report_if_due();
    snap_expire();
    highways_follow_lobby(online_client() != nullptr, self);
    background_frame_cap();
    server_list_mouse(self);
    menu_mouse(self);
}

#include "fst_native.h"

// ---------------------------------------------------------------- patching
static uint8_t* alloc_near(uintptr_t target) {
    SYSTEM_INFO si; GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    uintptr_t lo = target > 0x70000000 ? target - 0x70000000 : gran;
    for (uintptr_t a = (target - 0x10000000) & ~(gran - 1); a > lo; a -= gran) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((void*)a, &mbi, sizeof mbi)) continue;
        if (mbi.State != MEM_FREE) continue;
        void* p = VirtualAlloc((void*)a, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (p) return (uint8_t*)p;
    }
    return nullptr;
}

static void write_code(void* at, const void* bytes, size_t n) {
    DWORD old;
    VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old);
    std::copy_n((const uint8_t*)bytes, n, (uint8_t*)at);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
}

// relay: jmp [rip+0]; dq target
static uint8_t* make_relay(uint8_t*& nearMem, void* target) {
    uint8_t* r = nearMem;
    r[0] = 0xFF; r[1] = 0x25; *(uint32_t*)(r + 2) = 0;
    *(void**)(r + 6) = target;
    nearMem += 16;
    return r;
}

// Redirect a function's first `len` bytes (whole, position-independent
// instructions) to `detour`; returns a trampoline that runs the original.
// prepare_hook builds everything but leaves the target alone; writing `patch` there turns the hook on.
static void* prepare_hook(uint8_t*& nearMem, uint8_t* target, size_t len, void* detour, uint8_t (&patch)[16]) {
    uint8_t* tramp = nearMem; nearMem += 32;
    std::copy_n(target, len, tramp);  // len <= 16, the slot is 32 bytes
    tramp[len] = 0xE9;
    *(int32_t*)(tramp + len + 1) = (int32_t)((target + len) - (tramp + len + 5));
    uint8_t* relay = make_relay(nearMem, detour);
    patch[0] = 0xE9;
    *(int32_t*)(patch + 1) = (int32_t)(relay - (target + 5));
    for (size_t i = 5; i < len; i++) patch[i] = 0x90;
    return tramp;
}

static void* hook_prologue(uint8_t*& nearMem, uint8_t* target, size_t len, void* detour) {
    uint8_t patch[16];
    void* tramp = prepare_hook(nearMem, target, len, detour, patch);
    write_code(target, patch, len);
    return tramp;
}

#include "fst_highways.h"
#include "fst_plays.h"
#include "fst_serverlist.h"
#include "fst_menumouse.h"
#include "fst_escape.h"

// ---------------------------------------------------------------- init
static DWORD WINAPI init_thread(void*) {
    HMODULE ga = nullptr;
    for (int i = 0; i < 6000 && !(ga = GetModuleHandleW(L"GameAssembly.dll")); i++) Sleep(5);
    if (!ga) { logf("GameAssembly.dll never loaded; inactive"); return 0; }
    g_base = (uintptr_t)ga;
    auto* nt = (IMAGE_NT_HEADERS64*)(g_base + ((IMAGE_DOS_HEADER*)ga)->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != kTimeDateStamp || nt->OptionalHeader.SizeOfImage != kSizeOfImage) {
        logf("GameAssembly.dll is a different build (stamp %08x size %x); inactive",
             nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
        return 0;
    }
    uint8_t* call = (uint8_t*)(g_base + RVA_PoolCreateCall);
    if (call[0] != 0xE8 || (uintptr_t)(call + 5 + *(int32_t*)(call + 1)) != g_base + RVA_ActivatorCreate) {
        logf("pool create call is not what FST expects (another mod patched it?); inactive");
        return 0;
    }
    uint8_t* scan = (uint8_t*)(g_base + RVA_ScanLoop);
    bool hookScan = memcmp(scan, kScanLoopPrologue, sizeof kScanLoopPrologue) == 0;

    il2cpp.object_new = (decltype(il2cpp.object_new))GetProcAddress(ga, "il2cpp_object_new");
    il2cpp.class_from_il2cpp_type = (decltype(il2cpp.class_from_il2cpp_type))GetProcAddress(ga, "il2cpp_class_from_il2cpp_type");
    il2cpp.class_get_method_from_name = (decltype(il2cpp.class_get_method_from_name))GetProcAddress(ga, "il2cpp_class_get_method_from_name");
    il2cpp.method_get_class = (decltype(il2cpp.method_get_class))GetProcAddress(ga, "il2cpp_method_get_class");
    il2cpp.class_is_abstract = (decltype(il2cpp.class_is_abstract))GetProcAddress(ga, "il2cpp_class_is_abstract");
    il2cpp.class_is_valuetype = (decltype(il2cpp.class_is_valuetype))GetProcAddress(ga, "il2cpp_class_is_valuetype");
    il2cpp.class_get_name = (decltype(il2cpp.class_get_name))GetProcAddress(ga, "il2cpp_class_get_name");
    if (!il2cpp.object_new || !il2cpp.class_from_il2cpp_type || !il2cpp.class_get_method_from_name ||
        !il2cpp.method_get_class || !il2cpp.class_is_abstract || !il2cpp.class_is_valuetype) {
        logf("il2cpp API incomplete; inactive");
        return 0;
    }
    game_ActivatorCreate = (CreateFn)(g_base + RVA_ActivatorCreate);

    uint8_t* nearMem = alloc_near(g_base);
    if (!nearMem) { logf("could not allocate memory near GameAssembly; inactive"); return 0; }
#ifndef FST_ONLY_F9  // test build (build_onlyf9.bat): only the F9 trigger, so scans are the game's own

    if (hookScan) orig_ScanLoop = (ScanLoopFn)hook_prologue(nearMem, scan, sizeof kScanLoopPrologue, (void*)hk_ScanLoop);
    uint8_t* relay = make_relay(nearMem, (void*)fast_create);
    int32_t rel = (int32_t)(relay - (call + 5));
    write_code(call + 1, &rel, 4);
    logf("patched pool object creation (GameAssembly at %p)%s", ga, hookScan ? "" : "; scan timing log off");

    uint8_t* take = (uint8_t*)(g_base + RVA_PoolTryTake);
    uint8_t* steal = (uint8_t*)(g_base + RVA_PoolTrySteal);
    if (memcmp(take, kTryTakePrologue, sizeof kTryTakePrologue) == 0 &&
        memcmp(steal, kTryStealPrologue, sizeof kTryStealPrologue) == 0) {
        orig_TryTake = (PoolTakeFn)hook_prologue(nearMem, take, sizeof kTryTakePrologue, (void*)hk_TryTake);
        orig_TrySteal = (PoolTakeFn)hook_prologue(nearMem, steal, sizeof kTryStealPrologue, (void*)hk_TrySteal);
        logf("patched empty-pool lookups");
        uint8_t* get = (uint8_t*)(g_base + RVA_PoolGet);
        p_gchandle_new = (decltype(p_gchandle_new))GetProcAddress(ga, "il2cpp_gchandle_new");
        if (p_gchandle_new && memcmp(get, kPoolGetPrologue, sizeof kPoolGetPrologue) == 0) {
            game_TlGetValue = (TlGetFn)(g_base + RVA_TlGetValue);
            orig_PoolGet = (PoolGetFn)hook_prologue(nearMem, get, sizeof kPoolGetPrologue, (void*)hk_PoolGet);
            logf("patched pool Get");
        if (g_countTypes) { logf("debug: counting pool objects per class"); if (HANDLE t = CreateThread(nullptr, 0, count_logger, nullptr, 0, nullptr)) CloseHandle(t); }
        } else {
            logf("pool Get code is not what FST expects; Get fast path off");
        }
    } else {
        logf("pool lookup code is not what FST expects; empty-pool shortcut off");
    }

    uint8_t* hcall = (uint8_t*)(g_base + RVA_HashComputeCall);
    p_array_new_specific = (decltype(p_array_new_specific))GetProcAddress(ga, "il2cpp_array_new_specific");
    if (p_array_new_specific && hcall[0] == 0xE8 &&
        (uintptr_t)(hcall + 5 + *(int32_t*)(hcall + 1)) == g_base + RVA_ComputeHash) {
        game_ComputeHash = (ComputeHashFn)(g_base + RVA_ComputeHash);
        uint8_t* r = make_relay(nearMem, (void*)fast_compute_hash);
        int32_t hrel = (int32_t)(r - (hcall + 5));
        write_code(hcall + 1, &hrel, 4);
        logf("patched chart MD5");
    } else {
        logf("chart MD5 call is not what FST expects; native MD5 off");
    }

    uint8_t* collect = (uint8_t*)(g_base + RVA_Collect);
    uint8_t* rat = (uint8_t*)(g_base + RVA_ReadAllText);
    uint8_t* rab = (uint8_t*)(g_base + RVA_ReadAllBytes);
    p_array_new = (decltype(p_array_new))GetProcAddress(ga, "il2cpp_array_new");
    p_get_corlib = (decltype(p_get_corlib))GetProcAddress(ga, "il2cpp_get_corlib");
    p_class_from_name = (decltype(p_class_from_name))GetProcAddress(ga, "il2cpp_class_from_name");
    if (hookScan && p_array_new && p_get_corlib && p_class_from_name &&
        memcmp(collect, kCollectPrologue, sizeof kCollectPrologue) == 0 &&
        memcmp(rat, kReadAllTextPrologue, sizeof kReadAllTextPrologue) == 0 &&
        memcmp(rab, kReadAllBytesPrologue, sizeof kReadAllBytesPrologue) == 0) {
        game_DetectEncoding = (DetectFn)(g_base + RVA_DetectEncoding);
        game_GetString = (GetStringFn)(g_base + RVA_EncodingGetString);
        orig_Collect = (CollectFn)hook_prologue(nearMem, collect, sizeof kCollectPrologue, (void*)hk_Collect);
        orig_ReadAllText = (ReadTextFn)hook_prologue(nearMem, rat, sizeof kReadAllTextPrologue, (void*)hk_ReadAllText);
        orig_ReadAllBytes = (ReadBytesFn)hook_prologue(nearMem, rab, sizeof kReadAllBytesPrologue, (void*)hk_ReadAllBytes);
        logf("patched file reads for prefetch");
        uint8_t* wi = (uint8_t*)(g_base + RVA_WriteIni);
        if (memcmp(wi, kWriteIniPrologue, sizeof kWriteIniPrologue) == 0) {
            orig_WriteIni = (WriteIniFn)hook_prologue(nearMem, wi, sizeof kWriteIniPrologue, (void*)hk_WriteIni);
            logf("patched song.ini write-back (to know which folders a scan writes to)");
        } else {
            logf("song.ini write-back code is not what FST expects; cache-write times only for songs from the cache");
        }
        uint8_t* ef = (uint8_t*)(g_base + RVA_EnumerateFiles);
        p_string_new_utf16 = (decltype(p_string_new_utf16))GetProcAddress(ga, "il2cpp_string_new_utf16");
        p_wbarrier_arr = (decltype(p_wbarrier_arr))GetProcAddress(ga, "il2cpp_gc_wbarrier_set_field");
        if (p_string_new_utf16 && p_wbarrier_arr && memcmp(ef, kEnumerateFilesPrologue, sizeof kEnumerateFilesPrologue) == 0) {
            orig_EnumerateFiles = (EnumFilesFn)hook_prologue(nearMem, ef, sizeof kEnumerateFilesPrologue, (void*)hk_EnumerateFiles);
            logf("patched folder listings");
            uint8_t* cl = (uint8_t*)(g_base + RVA_CacheLoad);
            uint8_t* e3 = (uint8_t*)(g_base + RVA_EnumerateFiles3);
            if (memcmp(cl, kCacheLoadPrologue, sizeof kCacheLoadPrologue) == 0 &&
                memcmp(e3, kEnumerateFiles3Prologue, sizeof kEnumerateFiles3Prologue) == 0) {
                orig_CacheLoad = (CacheLoadFn)hook_prologue(nearMem, cl, sizeof kCacheLoadPrologue, (void*)hk_CacheLoad);
                orig_EnumerateFiles3 = (EnumFiles3Fn)hook_prologue(nearMem, e3, sizeof kEnumerateFiles3Prologue, (void*)hk_EnumerateFiles3);
                logf("patched cache load and folder walk (songs snapshot)");
                uint8_t* de = (uint8_t*)(g_base + RVA_DirInfoEnumerateFiles);
                if (memcmp(de, kDirInfoEnumerateFilesPrologue, sizeof kDirInfoEnumerateFilesPrologue) == 0) {
                    orig_DirInfoEnumerateFiles = (DirEnumFn)hook_prologue(nearMem, de, sizeof kDirInfoEnumerateFilesPrologue, (void*)hk_DirInfoEnumerateFiles);
                    logf("patched FileInfo listings");
                    uint8_t* mx = (uint8_t*)(g_base + RVA_MonoIOExists);
                    if (memcmp(mx, kMonoIOExistsPrologue, sizeof kMonoIOExistsPrologue) == 0) {
                        orig_MonoIOExists = (MonoExistsFn)hook_prologue(nearMem, mx, sizeof kMonoIOExistsPrologue, (void*)hk_MonoIOExists);
                        logf("patched folder-collection exists checks");
                    } else {
                        logf("exists-check code is not what FST expects; off");
                    }
                    uint8_t* ga2 = (uint8_t*)(g_base + RVA_FileGetAttributes);
                    if (memcmp(ga2, kFileGetAttributesPrologue, sizeof kFileGetAttributesPrologue) == 0) {
                        orig_FileGetAttributes = (GetAttrsFn)hook_prologue(nearMem, ga2, sizeof kFileGetAttributesPrologue, (void*)hk_FileGetAttributes);
                        logf("patched song entry attribute checks");
                    } else {
                        logf("attribute-check code is not what FST expects; off");
                    }
                } else {
                    logf("FileInfo listing code is not what FST expects; off");
                }
            } else {
                logf("cache load / folder walk code is not what FST expects; songs snapshot off");
            }
        } else {
            logf("folder listing code is not what FST expects; off");
        }
    } else {
        logf("file read code is not what FST expects; prefetch off");
    }

    uint8_t* sw = (uint8_t*)(g_base + RVA_SharedStartsWith);
    if (memcmp(sw, kSharedStartsWithPrologue, sizeof kSharedStartsWithPrologue) == 0) {
        g_startsWithCharMI = (void* volatile*)(g_base + RVA_StartsWithCharMI);
        orig_StartsWith = (StartsWithFn)hook_prologue(nearMem, sw, sizeof kSharedStartsWithPrologue, (void*)hk_StartsWith);
        logf("patched StartsWith<char>");
    } else {
        logf("StartsWith code is not what FST expects; off");
    }

    uint8_t* wc = (uint8_t*)(g_base + RVA_WriteCache);
    uint8_t* fa = (uint8_t*)(g_base + RVA_FillAttributeInfo);
    if (memcmp(wc, kWriteCachePrologue, sizeof kWriteCachePrologue) == 0 &&
        memcmp(fa, kFillAttrPrologue, sizeof kFillAttrPrologue) == 0) {
        game_GetIniPath = (PathGetterFn)(g_base + RVA_GetIniPath);
        game_GetChartPath = (PathGetterFn)(g_base + RVA_GetChartPath);
        orig_WriteCache = (WriteCacheFn)hook_prologue(nearMem, wc, sizeof kWriteCachePrologue, (void*)hk_WriteCache);
        orig_FillAttr = (FillAttrFn)hook_prologue(nearMem, fa, sizeof kFillAttrPrologue, (void*)hk_FillAttr);
        logf("patched song cache write");
    } else {
        logf("song cache write code is not what FST expects; off");
    }

    uint8_t* cs = (uint8_t*)(g_base + RVA_ChartStep);
    if (g_mid.envOff) logf("native .mid step off (FST_MIDSCAN=0)");
    if (g_chart.envOff) logf("native .chart step off (FST_CHARTSCAN=0)");
    if (g_mid.envOff && g_chart.envOff) {
    } else if (game_GetChartPath && memcmp(cs, kChartStepPrologue, sizeof kChartStepPrologue) == 0) {
        game_IsMidiChart = (decltype(game_IsMidiChart))(g_base + RVA_IsMidiChart);
        game_FileCacheGet = (decltype(game_FileCacheGet))(g_base + RVA_FileCacheGet);
        game_ComputeChecksum = (decltype(game_ComputeChecksum))(g_base + RVA_ComputeChecksum);
        game_SettingGet = (decltype(game_SettingGet))(g_base + RVA_SettingGet);
        game_TryGetByChecksum = (decltype(game_TryGetByChecksum))(g_base + RVA_TryGetByChecksum);
        game_ChecksumEquals = (decltype(game_ChecksumEquals))(g_base + RVA_ChecksumEquals);
        game_Concat4 = (decltype(game_Concat4))(g_base + RVA_StringConcat4);
        game_ListAdd = (decltype(game_ListAdd))(g_base + RVA_ListAdd);
        orig_ChartStep = (ChartStepFn)hook_prologue(nearMem, cs, sizeof kChartStepPrologue, (void*)hk_ChartStep);
        logf("patched chart step (native .mid and .chart presence scan%s)", g_mid.checkAll || g_chart.checkAll ? ", comparing charts with the game" : "");
        mid_check_load();
    } else {
        logf("chart step code is not what FST expects; native .mid and .chart steps off");
    }

#else
    (void)hookScan;
    logf("TEST BUILD: only the F9 trigger is patched; scans run the game's own code");
#endif
    uint8_t* gvu = (uint8_t*)(g_base + RVA_BaseMenuUpdate);
    p_class_get_type = (decltype(p_class_get_type))GetProcAddress(ga, "il2cpp_class_get_type");
    p_type_get_object = (decltype(p_type_get_object))GetProcAddress(ga, "il2cpp_type_get_object");
    p_gchandle_new_weakref = (decltype(p_gchandle_new_weakref))GetProcAddress(ga, "il2cpp_gchandle_new_weakref");
    p_gchandle_get_target = (decltype(p_gchandle_get_target))GetProcAddress(ga, "il2cpp_gchandle_get_target");
    p_wbarrier = (decltype(p_wbarrier))GetProcAddress(ga, "il2cpp_gc_wbarrier_set_field");
    if (p_class_get_type && p_type_get_object && p_gchandle_new_weakref && p_gchandle_get_target && p_wbarrier &&
        memcmp(gvu, kMenuUpdatePrologue, sizeof kMenuUpdatePrologue) == 0) {
        game_SongScanRoutine = (ObjBoolFn)(g_base + RVA_SongScanRoutine);
        game_FindObjectOfType = (ObjBoolFn)(g_base + RVA_FindObjectOfType);
        game_StartCoroutine = (StartCoFn)(g_base + RVA_StartCoroutine);
        game_SetActive = (SetActiveFn)(g_base + RVA_GameObjectSetActive);
        game_GetGameObject = (ObjFn)(g_base + RVA_ComponentGetGameObject);
        game_ActiveInHierarchy = (BoolGetFn)(g_base + RVA_GameObjectActiveInHierarchy);
        orig_MenuUpdate = (MenuUpdateFn)hook_prologue(nearMem, gvu, sizeof kMenuUpdatePrologue, (void*)hk_MenuUpdate);
        hook_escape(nearMem);
        logf("F9 rescan hotkey ready");
        if (HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, L"Local\\FST.Rescan")) {
            if (GetLastError() == ERROR_ALREADY_EXISTS) logf("another program already made Local\\FST.Rescan (a second Clone Hero with FST?); requests may go to either");
            if (HANDLE t = CreateThread(nullptr, 0, request_thread, evt, 0, nullptr)) {
                CloseHandle(t);
                write_status("idle", "", 0, false);
                logf("rescan requests ready (Local\\FST.Rescan)");
            }
        } else {
            logf("couldn't create Local\\FST.Rescan (error %lu); rescan requests off", GetLastError());
        }
        uint8_t* mm = (uint8_t*)(g_base + RVA_MenuMusicPlay);
        if (memcmp(mm, kMenuMusicPlayPrologue, sizeof kMenuMusicPlayPrologue) == 0)
            orig_MenuMusicPlay = (MenuMusicFn)hook_prologue(nearMem, mm, sizeof kMenuMusicPlayPrologue, (void*)hk_MenuMusicPlay);
        else
            logf("menu music code is not what FST expects; menu music may start after an F9 scan in song select");
        static const uint8_t kApplyFrameRatePrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x20};
        if (memcmp((void*)(g_base + RVA_ApplyFrameRate), kApplyFrameRatePrologue, sizeof kApplyFrameRatePrologue) == 0) {
            game_ApplyFrameRate = (ApplyFrameRateFn)(g_base + RVA_ApplyFrameRate);
            game_SetVSyncCount = (SetIntFn)(g_base + RVA_SetVSyncCount);
            game_GetVSyncCount = (GetIntFn)(g_base + RVA_GetVSyncCount);
            game_SetTargetFrameRate = (SetIntFn)(g_base + RVA_SetTargetFrameRate);
            logf("background frame cap ready");
        } else {
            logf("frame-rate code is not what FST expects; background frame cap off");
        }
        wchar_t sc[8];
        if (GetEnvironmentVariableW(L"FST_SEND_CHUNKS", sc, 8)) g_sendChunks = std::max(0, std::min(_wtoi(sc), kSendAll));
        uint8_t* pump = (uint8_t*)(g_base + RVA_SyncPump);
        // In this build the pump has the chunk sender inlined (if sending, send one chunk of up to
        // 50; clear the flag when the list is done); FST's pump calls the sender itself instead.
        static const uint8_t kPump[10] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x30, 0x80, 0x79, 0x18, 0x00};
        static const uint8_t kSender[6] = {0x48, 0x89, 0x5c, 0x24, 0x18, 0x57};  // the chunk sender's own start
        if (g_sendChunks == 0) {
            logf("faster song-list upload off (FST_SEND_CHUNKS=0)");
        } else if (memcmp(pump, kPump, sizeof kPump) == 0 &&
                   memcmp((uint8_t*)(g_base + RVA_SendHashChunk), kSender, sizeof kSender) == 0) {
            uint8_t* r = make_relay(nearMem, (void*)hk_SyncPump);
            uint8_t patch[5] = {0xE9};
            *(int32_t*)(patch + 1) = (int32_t)(r - (pump + 5));
            write_code(pump, patch, 5);
            if (g_sendChunks >= kSendAll) logf("faster song-list upload ready (whole list at once)");
            else logf("faster song-list upload ready (%d chunks per frame)", g_sendChunks);
        } else {
            logf("song-list upload code is not what FST expects; faster upload off");
        }
        if (g_netLog) {
            // push rbx; push ...: whole instructions, position independent
            static const uint8_t kSendPro[4][6] = {{0x40, 0x53, 0x56, 0x57, 0x41, 0x56}, {0x40, 0x53, 0x56, 0x57, 0x41, 0x54},
                                                   {0x40, 0x53, 0x55, 0x57, 0x41, 0x56}, {0x40, 0x53, 0x55, 0x56, 0x57}};
            static const uint8_t kRecvPro[4] = {0x48, 0x89, 0x5c, 0x24};  // mov [rsp+xx], rbx (5 bytes)
            void* sendDetours[4] = {(void*)hk_NetSend<0>, (void*)hk_NetSend<1>, (void*)hk_NetSend<2>, (void*)hk_NetSend<3>};

            int ok = 0;
            for (int i = 0; i < 4; i++) {
                uint8_t* t = (uint8_t*)(g_base + g_sendHooks[i].rva);
                if (memcmp(t, kSendPro[i], g_sendHooks[i].len) == 0) { g_sendHooks[i].orig = (Pass6Fn)hook_prologue(nearMem, t, g_sendHooks[i].len, sendDetours[i]); ok++; }
                else logf("debug: send hook %d skipped (bytes %02x %02x %02x %02x %02x %02x)", i, t[0], t[1], t[2], t[3], t[4], t[5]);
            }
            // (A hook on the generic message reader at 0x5e2e70 crashed: it doesn't always return a message object.)
            logf("debug: online message log on (%d of 4 send hooks)", ok);
        }
    } else {
        logf("F9 hotkey code is not what FST expects; off");
    }
    install_highways(nearMem);
#ifndef FST_ONLY_F9
    install_missed(nearMem);
#endif
    return 0;
}

// ---------------------------------------------------------------- long paths
// Clone Hero's executable doesn't declare itself long-path aware, so Windows refuses paths of
// MAX_PATH (260) characters or more everywhere in the game (song.ini, charts, audio, art) and
// such songs end up in badsongs.txt. Windows records that declaration in the process's PEB
// (BitField at +0x03, bit 7: IsLongPathAwareProcess); FST sets it when it loads, before the
// game touches any song files. It only has an effect when Windows' own "Enable Win32 long
// paths" setting is on (LongPathsEnabled); FST doesn't change that setting.
// long_paths=0 in FST.ini (or FST_LONGPATHS=0) turns this off.
// Windows looks at it each time a file is opened, so it can be switched later too; songs already
// left out for their path come in with the next scan.
static void apply_long_paths() {
    auto* peb = (uint8_t*)__readgsqword(0x60);
    if (!g_longPaths) { peb[3] &= 0x7f; logf("long paths: off"); return; }
    peb[3] |= 0x80;
    auto enabled = (BOOLEAN (NTAPI*)())GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlAreLongPathsEnabled");
    if (enabled && enabled()) logf("long paths: on");
    else logf("long paths: Windows' \"Enable Win32 long paths\" setting is off, so songs with paths of 260+ characters still won't load");
}

static void enable_long_paths() {  // as the game starts
    if (g_longPaths) apply_long_paths();
    else logf("long paths: off");  // left as the game has it
}

// ---------------------------------------------------------------- FST's own files
// FST.ini stays next to the dll, where people look for settings. Everything else FST writes
// goes in a folder of its own there, FST. Up to v2.3.0 those files were next to the dll too:
// they are moved in (see also take_in_old_plays). If the folder can't be made, they stay there.
static void open_files(HINSTANCE inst) {
    wchar_t dll[MAX_PATH];
    DWORD len = GetModuleFileNameW(inst, dll, MAX_PATH);
    if (!len || len >= MAX_PATH) return;
    std::wstring game(dll, len);
    game.resize(game.rfind(L'\\') + 1);
    std::wstring own = game + L"FST";
    CreateDirectoryW(own.c_str(), nullptr);
    DWORD a = GetFileAttributesW(own.c_str());
    own = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? own + L'\\' : game;

    auto set = [](wchar_t (&to)[MAX_PATH], const std::wstring& p) { if (p.size() < MAX_PATH) wcscpy_s(to, p.c_str()); };
    set(g_iniPath, game + L"FST.ini");
    // A file still next to the dll is the newer one: an FST from before the folder has run since.
    auto mine = [&](const wchar_t* name, DWORD replace) {
        if (own != game) MoveFileExW((game + name).c_str(), (own + name).c_str(), replace);
        return own + name;
    };
    std::wstring log = mine(L"FST.log", MOVEFILE_REPLACE_EXISTING);
    set(g_statusPath, mine(L"FST.status", MOVEFILE_REPLACE_EXISTING));
    set(g_midCheckPath, mine(L"FST.midcheck", MOVEFILE_REPLACE_EXISTING));
    set(g_memPath, own + L"FST.scanned");
    set(g_playsPath, mine(L"FST.plays", 0));  // never over plays already there
    g_log = _wfsopen(log.c_str(), L"w", _SH_DENYNO);  // readable while the game runs
}

// ---------------------------------------------------------------- settings changed while the game runs
// Looks at FST.ini's time and size four times a second. A change counts once the file has been the
// same for two looks in a row, so one that is still being written isn't read half done. While some other
// program keeps it to itself, Windows would answer with the defaults, so FST waits until it can be read.
static DWORD WINAPI settings_thread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    auto look = [] {
        WIN32_FILE_ATTRIBUTE_DATA a = {};
        if (!GetFileAttributesExW(g_iniPath, GetFileExInfoStandard, &a)) a = {};  // no file: everything at its default
        return std::array<DWORD, 3>{a.ftLastWriteTime.dwLowDateTime, a.ftLastWriteTime.dwHighDateTime, a.nFileSizeLow};
    };
    auto readable = [] {
        HANDLE h = CreateFileW(g_iniPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
        CloseHandle(h);
        return true;
    };
    std::array<DWORD, 3> used = {~0u, ~0u, ~0u}, before = look();  // read once more at first: it may have changed since the game started
    for (;;) {
        Sleep(250);
        const auto now = look();
        const bool settled = now == before;
        before = now;
        if (!settled || now == used || !readable()) continue;
        for (Option* o : kOptions)
            if (o->refresh()) {
                if (o == &g_longPaths) apply_long_paths();
                else logf("FST.ini changed: %ls %s", o->key, *o ? "on" : "off");
            }
        g_layoutsRead = read_layouts();
        if (readable() && look() == now) used = now;  // else once more
    }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        open_files(inst);
        if (g_log) { fputc(0xEF, g_log), fputc(0xBB, g_log), fputc(0xBF, g_log); }  // UTF-8 BOM, so viewers don't garble non-English names
        logf("Faster Scanning Thing %s loaded", kVersion);
        for (Option* o : kOptions) o->refresh();
        enable_long_paths();
#ifndef FST_ONLY_F9
        start_plays();
#endif
        if (HANDLE t = CreateThread(nullptr, 0, settings_thread, nullptr, 0, nullptr)) CloseHandle(t);
        if (HANDLE t = CreateThread(nullptr, 0, init_thread, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
