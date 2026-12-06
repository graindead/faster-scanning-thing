// Faster Scanning Thing (FST): makes Clone Hero's full song scan faster without changing what it produces.
//
// Loads as winhttp.dll (every export forwards to the system copy), waits for
// GameAssembly.dll, checks it is the exact build this was written against
// (Clone Hero v1.1.0.6161), checks the bytes at every place it patches, and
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
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "user32.lib")
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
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

static const char* kVersion = "1.7.5";

// ---------------------------------------------------------------- build pin
// Clone Hero v1.1.0.6161-final GameAssembly.dll
static constexpr uint32_t kTimeDateStamp = 0x6af745a7;
static constexpr uint32_t kSizeOfImage = 0x4578000;

// In ObjectPool<object>.Get (RVA 0x1024f30): call System.Activator.CreateInstance<object>(MethodInfo*)
static constexpr uintptr_t RVA_PoolCreateCall = 0x10250b2;
static constexpr uintptr_t RVA_ActivatorCreate = 0x63b900;
static constexpr uintptr_t RVA_ScanLoop = 0xca610;  // full-scan folder loop, only used for the log line
static const uint8_t kScanLoopPrologue[7] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x48, 0x08};

// Per-thread pool (ObjectPool<T>.ThreadPool, shared <object> code):
//   +0x10 int max, +0x18 List<T> items, +0x20 object lock, +0x28 int count
// TryTake: lock; if count > 0 pop last. TrySteal: TryEnter lock; same.
// Both start with *out = null and return false when count is 0.
static constexpr uintptr_t RVA_PoolTryTake = 0xffc090;   // bool (ThreadPool*, T* out, MI*)
static constexpr uintptr_t RVA_PoolTrySteal = 0xffbda0;  // bool (ThreadPool*, T* out, MI*)
static const uint8_t kTryTakePrologue[7] = {0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x5b, 0x18};
static const uint8_t kTryStealPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x10};
static constexpr size_t kPoolCount = 0x28;

// In the chart-hash helper (RVA 0x20e1190: using var md5 = MD5.Create(); Set(md5.ComputeHash(data, 0, count))):
// call HashAlgorithm.ComputeHash(byte[], int, int) -> byte[]
static constexpr uintptr_t RVA_HashComputeCall = 0x20e1208;
static constexpr uintptr_t RVA_ComputeHash = 0x19c9df0;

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
struct ReadableName { const char* obfuscated; const char* name; bool guessed; };
static const ReadableName kReadableNames[] = {
    {u8"ÊµÊ¸Ê¸Ê²ËËÊ¾Ê¶Ê¿Ê¿Ê·", "MidiEvent", false},
    {u8"Ê¶Ê¶ÊºÊ·Ë€ÊµÊ½ÊºÊ¾Ê¶Ê¸", "ChannelEvent", false},
    {u8"Ê¶ËÊ³Ê¶Ê½Ê³Ê¸ÊºÊ¾Ê¾Ë€", "NoteEvent", false},
    {u8"Ê¿Ê´Ê²Ê½Ê³Ê½Ê¾Ê»Ê½ÊµÊ´", "MetaEvent", false},
    {u8"Ê»ËÊ¸Ê´Ê¹Ê¿ÊºËËÊ¸Ê¶", "BaseTextEvent", false},
    {u8"Ê¹Ê¼ÊºÊ´Ê´Ê¾Ê·ÊµÊ¸Ë€Ê¿", "SysExEvent", false},
    {u8"Ê¶Ê¹Ê¿Ê·Ê¸Ê¿Ê¼ÊµÊ·Ê´Ê¾", "NoteOnEvent", false},
    {u8"Ê¿ÊºÊ·Ê¾ÊºÊµËÊºÊ»Ê³Êº", "NoteOffEvent", false},
    {u8"Ê²Ê¹Ê¾Ê²ÊµÊ¹Ê½Ê³Ê¸Ê¸Ê¿", "ControlChangeEvent", false},
    {u8"Ê²Ê¿Ê²Ê´Ë€ÊµÊºÊ·Ê¶Ê¾Êº", "NoteAftertouchEvent", false},
    {u8"Ê¹Ê¼ÊµÊ¹ÊºËË€Ê²Ë€ÊµÊ·", "ProgramChangeEvent", false},
    {u8"Ê½Ê¶Ë€Ê·Ê¶ÊºÊ¸ÊºË€Ê²Ê³", "PitchBendEvent", false},
    {u8"Ë€ÊºÊ¸Ê³ÊºÊºÊ¾Ê´Ê½Ê¶Ê¸", "ChannelAftertouchEvent", false},
    {u8"Ê»Ê»Ê¹Ê²Ê½Ê½Ê¸Ë€Ê½ÊºË€", "NormalSysExEvent", false},
    {u8"Ë€Ê·Ê²Ê¾ÊµÊ»Ê¼Ê·Ê¶Ê²Ê¶", "EscapeSysExEvent", false},
    {u8"Ê²ÊµÊ¸Ê»Ë€Ê¸Ê¹Ê»ËÊ¿Ê¶", "TimeSignatureEvent", false},
    {u8"Ê³ÊºÊ³Ê¾Ê²ÊµËÊ»Ê´ÊºÊµ", "SequenceNumberEvent", false},
    {u8"Ê³Ê½Ê²Ê»Ê¸Ê¶Ê½Ê³ÊºÊ·Ê´", "PortPrefixEvent", false},
    {u8"Ê´Ê´Ë€Ê½ËÊ¹Ê³ÊºÊ½Ê»Ê¼", "UnknownMetaEvent", false},
    {u8"Ê·Ê²Ê¿Ê·Ê²Ê¶Ê´Ê²Ê³Ê³Ê·", "SetTempoEvent", false},
    {u8"Ê¹Ê·ËÊ·Ê»Ê´Ê¿Ê¼Ê·Ê»Ê¾", "EndOfTrackEvent", false},
    {u8"Ê¹Ë€Ê¹Ê³Ê¿ËËÊ¸Ê¼Ê²Êµ", "KeySignatureEvent", false},
    {u8"ÊºÊ²Ê·Ê¾Ê²Ê¿Ê¾Ê·Ê½Ê¿Ê¼", "SequencerSpecificEvent", false},
    {u8"ËÊ³Ê·Ê¾Ê»Ê¼ËÊ½ÊºÊ´Ê¶", "SmpteOffsetEvent", false},
    {u8"ËÊ¹Ê²Ê¿Ê½Ê½Ê¸Ê¾Ê¹Ê²Ê¹", "ChannelPrefixEvent", false},
    {u8"Ê³Ë€Ê¼Ê´Ê¿Ê²Ê¹Ê¶Ê¼ÊµÊº", "DeviceNameEvent", false},
    {u8"Ê´Ê»Ê¾Ê¾ËÊ»Ê¹ËËÊ¿Êº", "InstrumentNameEvent", false},
    {u8"Ê¶Ê¾Ê¶ËÊ¿Ê¾Ê²Ê¼Ê³Ê¶Êµ", "CuePointEvent", false},
    {u8"Ê·Ê¼Ê²Ê·Ê·Ê³Ê²ÊºÊ³Ê¾Êµ", "LyricEvent", false},
    {u8"Ê»Ê³ËÊ½Ê´Ê²ÊµÊ¸Ë€Ê·Ê¼", "CopyrightNoticeEvent", false},
    {u8"Ê¿ÊºÊºÊ²ÊµÊ¾Ê»ËÊ¿Ê¹Êµ", "ProgramNameEvent", false},
    {u8"Ê¿Ê¼Ê¼ÊµÊ³ÊºÊ¿Ê²Ê·Ê¶Ê¾", "MarkerEvent", false},
    {u8"Ë€Ê¾Ê´Ê½Ê²ÊºÊ¹Ê²Ê¼Ê¶Ê³", "SequenceTrackNameEvent", false},
    {u8"ËÊ²Ê¾Ê¸Ê·Ê¿Ê¶Ê»Ê·ÊµÊ¶", "TextEvent", false},
    {u8"ÊºÊ¾ÊºË€Ê¾Ê¶Ê²Ê·Ê·ÊºÊ³", "PhaseShiftSysexEvent", false},
    {u8"ÊºÊ·Ê½Ê¿Ê²Ê¸Ë€Ê¿Ê³Ê³Êº", "ChartObject", true},
    {u8"Ê¼Ê¿Ê·ÊµÊ²Ê¶Ê½ÊµÊ¿Ê³Ê·", "SustainedChartObject", true},
    {u8"Ê¾Ê³Ê¿Ê½Ê¸Ê¸Ê·Ê¾Ê¼Ê´Ê¿", "Note", true},
    {u8"Ê¼Ê³Ê¿Ê¼Ê¼Ê¾ÊºÊ¿ÊºÊ¸Ê¸", "TempoChange", true},
    {u8"ÊµÊ´Ê»ÊµÊ¶Ê¾ÊµÊ¾Ê³ÊµÊº", "TimeSignatureChange", true},
    {u8"Ê´Ê»ÊºÊ²Ê¸Ê¿Ê´Ê´Ê½ËË€", "VenueEvent", true},
    {u8"Ê¶Ê¿ÊºÊ´Ê»Ê½Ê¶Ê½ÊºÊ¼Êº", "Section", true},
    {u8"Ê¼Ê¿Ê²Ë€Ê¼Ë€ÊµÊ¹Ê¼Ê³Ê¾", "GlobalEvent", true},
    {u8"Ê¹Ê¿Ê¸Ê·Ê²Ê»ËÊºÊ¿Ê·Êµ", "VocalsEvent", true},
    {u8"Ê²Ë€Ê¿Ê¹Ê¹Ê»ÊµÊºÊ´Ê»Ê·", "TrackEvent", true},
    {u8"Ê²ÊµÊºÊ¹Ê¿ÊµÊ¹Ê·Ê¿Ê²Ê»", "DrumFill", true},
    {u8"Ê³Ê·Ê¸Ê½Ê³Ê¹Ê¶ËÊºÊ³Ê¿", "Lane", true},
    {u8"ÊµÊ·Ê³ËÊ¶ÊºÊ¼Ê²ÊµÊ´Ê´", "Solo", true},
    {u8"Ê·Ê²Ê·Ê´Ê¹Ê¸Ê²Ê²Ê¿Ê¹Ê¾", "VocalPhrase", true},
    {u8"Ê¸ÊµÊµÊ¾Ê¿Ë€ÊºÊ½Ê²Ê¾Ë", "StarPowerPhrase", true},
    {u8"Ê·Ê¿Ê½Ê½ÊµÊ»Ê¶Ê¹Ê¼Ê¼Êº", "ChartReadContext", true},
    {u8"ËÊ½Ë€Ê»Ê¿Ê¿Ê³Ê¸ÊµÊ´Êµ", "ObjectPool<T>", true},
    {u8"ÊºË€Ê¹Ê»Ë€Ê¾Ê¸Ê»Ê¾Ê½Êº", "SongScanner", true},
    {u8"ËÊ´Ê»Ê¹ÊµÊ¶Ê²ÊºÊ¸ËÊ¾", "FileCache", true},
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
static constexpr uintptr_t RVA_PoolGet = 0x1024f30;
static const uint8_t kPoolGetPrologue[8] = {0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xec, 0x20};
using PoolGetFn = Il2CppObject* (*)(Il2CppObject*, void*);
using TlGetFn = Il2CppObject* (*)(Il2CppObject*, void*);
static PoolGetFn orig_PoolGet;
static TlGetFn game_TlGetValue;
static uint32_t (*p_gchandle_new)(Il2CppObject*, bool);
static constexpr uintptr_t RVA_TlGetValue = 0xb24c90;

struct OwnEntry { Il2CppObject* outer; Il2CppObject* inner; };
static thread_local OwnEntry t_own[64];
static SRWLOCK g_pinLock = SRWLOCK_INIT;
static std::unordered_map<Il2CppObject*, uint32_t> g_pinned;  // outer pools kept alive so cached addresses stay valid
static std::atomic<uint64_t> g_getFast{0}, g_getOrig{0};

template <class T> static inline T at(const void* p, size_t off) { return *(T*)((const uint8_t*)p + off); }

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
    void* k = rgctx && rgctx[0xa0 / 8] ? type_arg_class(rgctx[0xa0 / 8]) : nullptr;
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
            own = game_TlGetValue(tl, rgctx[0x60 / 8]);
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
            void* cls = at<void*>(at<void*>(at<void*>(rgctx[0x98 / 8], 0x20), 0xc0), 0xf8);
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
        return fast_create(rgctx[0xa0 / 8]);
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

static constexpr uintptr_t RVA_Collect = 0xc5250;      // void (Scanner*, MI*): fills the folder set
static const uint8_t kCollectPrologue[5] = {0x48, 0x89, 0x4c, 0x24, 0x08};
static constexpr size_t kScannerPathSet = 0x90;        // HashSet<string>
static constexpr uintptr_t RVA_ReadAllText = 0x54f80;  // string (string path, MI*)
static const uint8_t kReadAllTextPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x10};
static constexpr uintptr_t RVA_ReadAllBytes = 0x56820; // byte[] (string path, MI*)
static const uint8_t kReadAllBytesPrologue[11] = {0x40, 0x53, 0x56, 0x57, 0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00};
static constexpr uintptr_t RVA_DetectEncoding = 0x4d170; // EncodingInfoRet* (EncodingInfoRet* ret, ByteSpan*, MI*)
static constexpr uintptr_t RVA_EncodingGetString = 0x19b45f0; // string (Encoding*, ByteSpan*, MI*)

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
static constexpr uintptr_t RVA_LibraryListOwner = 0x3cb5ab8;  // static field 0: List<SongEntry>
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
    orig_Collect(self, mi);
    QueryPerformanceCounter(&t1);
    Il2CppObject* set = at<Il2CppObject*>(self, kScannerPathSet);
    logf("folder collection: %.2f s, %d paths", (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart, set ? at<int32_t>(set, 0x20) : -1);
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
static constexpr uintptr_t RVA_CacheLoad = 0xc60b0;          // void (Scanner*, bool, MI*)
static const uint8_t kCacheLoadPrologue[9] = {0x88, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4c, 0x24, 0x08};
static constexpr uintptr_t RVA_EnumerateFiles3 = 0x1b21340;  // IEnumerable<string> (string, string, EnumerationOptions, MI*)
static const uint8_t kEnumerateFiles3Prologue[7] = {0x48, 0x83, 0xec, 0x38, 0x4d, 0x8b, 0xc8};
static constexpr uintptr_t RVA_GlobalVariablesTypeInfo = 0x3d081c8;  // static field 1 (0x8) = instance; +0x98 = List<string> song folders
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

// ---------------------------------------------------------------- folder listings
// The scan loop calls Directory.EnumerateFiles(folder) for every song folder,
// and the prefetch thread has already listed that folder (FindFirstFileEx,
// same OS order). When it has, we hand the game a string[] of the same full
// paths instead of letting it list the folder again. The first kListChecks
// served folders are also listed by the game's own code and compared; on any
// difference this is switched off for good.
static constexpr uintptr_t RVA_EnumerateFiles = 0x1b213e0;  // IEnumerable<string> (string path, MI*)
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
static constexpr uintptr_t RVA_DirInfoEnumerateFiles = 0x1b20420;  // IEnumerable<FileInfo> (DirectoryInfo*, MI*)
static const uint8_t kDirInfoEnumerateFilesPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x10};
static constexpr uintptr_t RVA_FileInfoCtorInternal = 0x1b22430;  // void (FileInfo*, string originalPath, string fullPath, string fileName, bool isNormalized, MI*)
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

// ---------------------------------------------------------------- StartsWith<char>
// The .chart parser calls MemoryExtensions.StartsWith<char>(ReadOnlySpan<char>,
// ReadOnlySpan<char>), which in this build runs the fully shared generic body
// (RVA 0x2c79f60). For char that body is: IsTypeComparableAsBytes<char> (true,
// size 2) -> value.Length > span.Length ? false : SequenceEqual(bytes, value.Length * 2).
// We do that compare directly when the call is for StartsWith<char> (its
// MethodInfo is in the metadata slot at RVA 0x3d22bf8); any other
// instantiation goes to the original.
struct SpanArg { const uint8_t* ptr; int32_t len; int32_t pad; };
static constexpr uintptr_t RVA_SharedStartsWith = 0x2c79f60;
static constexpr uintptr_t RVA_StartsWithCharMI = 0x3d22bf8;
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
static constexpr uintptr_t RVA_WriteCache = 0xc97b0;           // void (Scanner*, MI*)
static const uint8_t kWriteCachePrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x08};
static constexpr uintptr_t RVA_FillAttributeInfo = 0x1b03590;  // int (string, WIN32_FILE_ATTRIBUTE_DATA*, bool, MI*)
static const uint8_t kFillAttrPrologue[5] = {0x48, 0x89, 0x5c, 0x24, 0x20};
static constexpr uintptr_t RVA_SongListOwnerTypeInfo = 0x3cb5ab8;  // class whose static field 0 is List<SongEntry>
static constexpr uintptr_t RVA_GetIniPath = 0x3279a0;
static constexpr uintptr_t RVA_GetChartPath = 0x327550;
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

static void hk_WriteCache(Il2CppObject* self, void* mi) {
    std::unordered_map<std::u16string, WIN32_FILE_ATTRIBUTE_DATA> attrs;
    void* cls = *(void**)(g_base + RVA_SongListOwnerTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    Il2CppObject* list = statics ? *(Il2CppObject**)statics : nullptr;
    Il2CppArray* items = list ? at<Il2CppArray*>(list, 0x10) : nullptr;
    int32_t size = list ? at<int32_t>(list, 0x18) : 0;
    std::vector<std::u16string> paths;
    if (items && size > 0 && (uintptr_t)size <= items->max_length && collect_paths(items, size, paths)) {
        ULONGLONG t0 = GetTickCount64();
        std::vector<WIN32_FILE_ATTRIBUTE_DATA> data(paths.size());
        std::vector<uint8_t> ok(paths.size());
        std::atomic<size_t> next{0};
        auto work = [&] {
            for (size_t i; (i = next.fetch_add(64)) < paths.size();)
                for (size_t j = i; j < i + 64 && j < paths.size(); j++)
                    ok[j] = GetFileAttributesExW((LPCWSTR)paths[j].c_str(), GetFileExInfoStandard, &data[j]) != 0;
        };
        unsigned n = std::max(2u, std::min(16u, std::thread::hardware_concurrency()));
        std::vector<std::thread> ths;
        for (unsigned i = 0; i < n; i++) ths.emplace_back(work);
        for (auto& t : ths) t.join();
        attrs.reserve(paths.size());
        for (size_t i = 0; i < paths.size(); i++)
            if (ok[i]) attrs.emplace(attr_key(paths[i].data(), paths[i].size()), data[i]);
        logf("song cache write: pre-stat %zu paths (%zu ok) in %.2f s", paths.size(), attrs.size(), (GetTickCount64() - t0) / 1000.0);
    }
    uint64_t h0 = g_attrHits, m0 = g_attrMiss;
    struct Guard { ~Guard() { t_inWriteCache = false; t_attrs = nullptr; } } guard;
    t_attrs = attrs.empty() ? nullptr : &attrs;
    t_inWriteCache = true;
    orig_WriteCache(self, mi);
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

// ---------------------------------------------------------------- F9: rescan hotkey
// Settings > Scan Songs > Yes runs this (GeneralSettingsMenu coroutine, RVA 0x3972c0):
//   if (!songScan.isScanning)
//       songScan.scanCoroutine = songScan.StartCoroutine(songScan.ScanRoutine(true));
//   songScan.container.SetActive(true);
//   songScan.waitForFinish = true;
// The scan routine itself shows the progress screen, pauses menu music, runs
// the scan, reloads scores, refreshes song select and hides the screen again.
// F9 does the same three steps, from BaseMenu.Update (main thread, every
// frame while a menu is open), only while the game window has focus, no scan
// is running and the main menu or song select is on screen. (Not
// GlobalVariables.Update, which other mods may already hook.)
static constexpr uintptr_t RVA_BaseMenuUpdate = 0x256cd0;  // void (BaseMenu*, MI*); MainMenu and SongSelect call it
static const uint8_t kMenuUpdatePrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x30};
static constexpr uintptr_t RVA_SongScanTypeInfo = 0x3cea9f0;      // Il2CppClass* SongScan
static constexpr uintptr_t RVA_SongScanRoutine = 0x3954f0;        // IEnumerator (SongScan*, bool full, MI*)
static constexpr uintptr_t RVA_StartCoroutine = 0x289d450;        // Coroutine (MonoBehaviour*, IEnumerator, MI*)
static constexpr uintptr_t RVA_GameObjectSetActive = 0x289af90;   // void (GameObject*, bool, MI*)
static constexpr uintptr_t RVA_FindObjectOfType = 0x289ea10;      // Object (Type, bool includeInactive, MI*)
static constexpr uintptr_t RVA_ComponentGetGameObject = 0x2898440;   // GameObject (Component*, MI*)
static constexpr uintptr_t RVA_GameObjectActiveInHierarchy = 0x289b390; // bool (GameObject*, MI*)
// SongScan fields
static constexpr size_t kSsIsScanning = 0x20, kSsCoroutine = 0x28, kSsSongSelect = 0x58,
                        kSsMainMenu = 0x60, kSsContainer = 0x68, kSsWaitForFinish = 0x70;
static constexpr size_t kUnityCachedPtr = 0x10;  // UnityEngine.Object.m_CachedPtr (0 once destroyed)

using MenuUpdateFn = void (*)(Il2CppObject*, void*);
using ObjFn = Il2CppObject* (*)(Il2CppObject*, void*);
using ObjBoolFn = Il2CppObject* (*)(Il2CppObject*, bool, void*);
using BoolGetFn = bool (*)(Il2CppObject*, void*);
using SetActiveFn = void (*)(Il2CppObject*, bool, void*);
using StartCoFn = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, void*);
static MenuUpdateFn orig_MenuUpdate;
static ObjBoolFn game_SongScanRoutine, game_FindObjectOfType;
static StartCoFn game_StartCoroutine;
static SetActiveFn game_SetActive;
static ObjFn game_GetGameObject;
static BoolGetFn game_ActiveInHierarchy;
static void* (*p_class_get_type)(void*);
static Il2CppObject* (*p_type_get_object)(void*);
static uint32_t (*p_gchandle_new_weakref)(Il2CppObject*, bool);
static Il2CppObject* (*p_gchandle_get_target)(uint32_t);
static void (*p_wbarrier)(Il2CppObject*, void**, void*);
static uint32_t g_songScanHandle;
static bool g_refreshPending;  // an F9 scan is running; refresh song select when it ends
static bool g_holdMenuMusic;   // that F9 scan was started in song select (see hk_MenuMusicPlay)
static bool g_f9Down;

static bool unity_alive(Il2CppObject* o) { return o && at<void*>(o, kUnityCachedPtr) != nullptr; }

static bool on_screen(Il2CppObject* component) {
    if (!unity_alive(component)) return false;
    Il2CppObject* go = game_GetGameObject(component, nullptr);
    return unity_alive(go) && game_ActiveInHierarchy(go, nullptr);
}

static Il2CppObject* find_song_scan() {
    Il2CppObject* ss = g_songScanHandle ? p_gchandle_get_target(g_songScanHandle) : nullptr;
    if (unity_alive(ss)) return ss;
    void* cls = *(void**)(g_base + RVA_SongScanTypeInfo);
    if (!cls) return nullptr;
    Il2CppObject* type = p_type_get_object(p_class_get_type(cls));
    if (!type) return nullptr;
    ss = game_FindObjectOfType(type, true, nullptr);
    if (!unity_alive(ss)) return nullptr;
    g_songScanHandle = p_gchandle_new_weakref(ss, false);
    return ss;
}

static bool window_is_ours() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// ---------------------------------------------------------------- F9 in an online lobby
// While connected to an online lobby, F9 also rescans (from any menu but the
// pause menu). The scan recomputes the stored song-list checksum; when it
// finishes and the checksum changed, FST re-sends it with the game's own
// sender (the one used when joining). The server, seeing a checksum it doesn't
// know, asks for the full list (ClientHashes) and the game answers on its own,
// so the lobby's shared song list updates without rejoining.
// FST_ONLINE_F9=0 turns this off.
static constexpr uintptr_t RVA_NetManagerTypeInfo = 0x3cdc150;  // CHNetManager; static field 0 = instance
static constexpr uintptr_t RVA_SongSyncTypeInfo = 0x3cb8540;    // song-sync class; static field 0 = list checksum (16 bytes)
static constexpr uintptr_t RVA_SendChecksum = 0x135ae0;         // void (SongSync*, MI*): builds and sends Checksum
static constexpr size_t kClientSongSync = 0xb8;
// Song-sync object state (a fresh one, made on connect, has all three at 0):
static constexpr size_t kSyncHashesSent = 0x10;   // int: hashes sent so far (50 per ClientHashes message)
static constexpr size_t kSyncSongsReceived = 0x14; // int: AvailableSongs entries received back
static constexpr size_t kSyncSending = 0x18;      // bool: a ClientHashes transfer is running
static ULONGLONG g_onlineResendDeadline = 0;
static const bool g_onlineF9 = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"FST_ONLINE_F9", v, 4) && v[0] == L'0'); }();
static bool g_onlineScanPending = false;
static uint8_t g_checksumBefore[16];

// The game's network client, but only while CHNetManager says Connected (2).
static Il2CppObject* online_client() {
    void* cls = *(void**)(g_base + RVA_NetManagerTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    Il2CppObject* mgr = statics ? at<Il2CppObject*>(statics, 0) : nullptr;
    if (!unity_alive(mgr) || at<int32_t>(mgr, 0x38) != 2) return nullptr;
    return at<Il2CppObject*>(mgr, 0x28);
}

static const uint8_t* list_checksum() {
    void* cls = *(void**)(g_base + RVA_SongSyncTypeInfo);
    return cls ? at<const uint8_t*>(cls, 0xb8) : nullptr;
}

static Il2CppObject* online_song_sync() {
    Il2CppObject* client = online_client();
    return client ? at<Il2CppObject*>(client, kClientSongSync) : nullptr;
}

// Returns true when done (sent or nothing to do), false to try again next frame.
static bool online_resend_checksum() {
    Il2CppObject* sync = online_song_sync();
    if (!sync) { logf("F9 (online): no longer connected; nothing sent"); return true; }
    const uint8_t* now = list_checksum();
    if (now && memcmp(now, g_checksumBefore, 16) == 0) { logf("F9 (online): song list unchanged; nothing to send"); return true; }
    if (at<uint8_t>(sync, kSyncSending)) {   // the game is mid-transfer: let it finish first
        if (GetTickCount64() < g_onlineResendDeadline) return false;
        logf("F9 (online): a song-list transfer never finished; not re-sending");
        return true;
    }
    // Same starting state as a freshly connected session, then the game's own join-time send.
    *(int32_t*)((uint8_t*)sync + kSyncHashesSent) = 0;
    *(int32_t*)((uint8_t*)sync + kSyncSongsReceived) = 0;
    *(uint8_t*)((uint8_t*)sync + kSyncSending) = 0;
    ((void (*)(Il2CppObject*, void*))(g_base + RVA_SendChecksum))(sync, nullptr);
    logf("F9 (online): song list changed; sent it to the server");
    return true;
}

// ---------------------------------------------------------------- faster song-list upload
// While a ClientHashes transfer is running, the lobby's per-frame update calls
// a tiny pump (RVA_SyncPump: "if sending, send the next chunk"), so the list
// goes up at one 50-song message per frame: ~620 frames for 31k songs. FST
// replaces the pump with one that calls the game's own chunk sender several
// times per frame. Each call serializes its message straight into the network
// writer before returning, so the reused message object is safe, and the
// server gets the same messages in the same order, just sooner.
// By default the whole list is queued in one frame; the network library then
// sends it as fast as the server confirms it.
// FST_SEND_CHUNKS=<n> sets chunks per frame instead (1 = the game's pace); 0 = off.
static constexpr uintptr_t RVA_SyncPump = 0x135630;       // void (SongSync*, MI*)
static constexpr uintptr_t RVA_SendHashChunk = 0x135960;  // void (SongSync*, MI*): sends the next <=50 hashes
static constexpr int kSendAll = 1000000;
static int g_sendChunks = kSendAll;
static ULONGLONG g_sendStartedAt = 0;
static int g_sendFrames = 0;
static ULONGLONG g_watchStartedAt = 0;   // start of the upload being watched for the server's answers
static ULONGLONG g_watchSentAt = 0;      // when its last chunk was handed to the network
static int32_t g_watchTotal = 0;
static Il2CppObject* g_syncReportObj = nullptr;

static void hk_SyncPump(Il2CppObject* sync, void*) {
    if (!at<uint8_t>(sync, kSyncSending)) return;
    auto send = (void (*)(Il2CppObject*, void*))(g_base + RVA_SendHashChunk);
    if (!g_sendStartedAt) { g_sendStartedAt = GetTickCount64(); g_sendFrames = 0; }
    g_sendFrames++;
    for (int i = 0; i < g_sendChunks; i++) {
        int32_t before = at<int32_t>(sync, kSyncHashesSent);
        send(sync, nullptr);
        if (!at<uint8_t>(sync, kSyncSending) || at<int32_t>(sync, kSyncHashesSent) == before) break;
    }
    if (!at<uint8_t>(sync, kSyncSending)) {
        logf("song list queued for the server: %d songs in %.2f s over %d frame%s",
             at<int32_t>(sync, kSyncHashesSent), (GetTickCount64() - g_sendStartedAt) / 1000.0, g_sendFrames, g_sendFrames == 1 ? "" : "s");
        g_watchStartedAt = g_sendStartedAt;
        g_watchSentAt = GetTickCount64();
        g_watchTotal = at<int32_t>(sync, kSyncHashesSent);
        g_syncReportObj = sync;
        g_sendStartedAt = 0;
    }
}

// After an upload, watch (once per frame) until the server has answered for
// every song, and log how long the whole exchange took from the first chunk.
static void sync_report_if_due() {
    if (!g_watchStartedAt) return;
    ULONGLONG now = GetTickCount64();
    Il2CppObject* sync = online_song_sync();
    if (!sync || sync != g_syncReportObj) { g_watchStartedAt = 0; return; }
    int32_t got = at<int32_t>(sync, kSyncSongsReceived);
    bool done = got >= g_watchTotal;
    if (!done && now - g_watchSentAt < 60000) return;
    void* cls = *(void**)(g_base + RVA_SongSyncTypeInfo);
    void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
    logf("server answered for %d of %d songs %.2f s after the first chunk (%.2f s after the last was sent)%s; %d available in this lobby",
         got, g_watchTotal, (now - g_watchStartedAt) / 1000.0, (now - g_watchSentAt) / 1000.0,
         done ? "" : " -- gave up waiting", statics ? at<int32_t>(statics, 0x10) : -1);
    g_watchStartedAt = 0;
}

// ---------------------------------------------------------------- rescan requests from other programs
// Truss (or anything else in the same Windows session) can ask for a rescan by
// setting the named event Local\FST.Rescan. A small thread waits on it and marks
// a request; the next main-menu, song-select or lobby frame picks it up like an
// F9 press (the game thread never waits on anything). The request doesn't need
// Clone Hero to be the focused window; every other F9 rule applies. If no menu
// frame picks it up within 0.6 s (the game is in a song, say), it's refused.
// FST.status (next to the dll) says how the last rescan went, for that program
// to read: {"state": "idle|scanning|done|refused", "reason", "seconds", "at",
// "source": "f9|request", "version"}. Rewritten whole on each change.
static wchar_t g_statusPath[MAX_PATH];
static std::mutex g_statusMu;
static std::atomic<ULONGLONG> g_requestAt{0};   // a request waiting for a menu frame (tick count), 0 if none
static std::atomic<bool> g_lastSeenOnline{false};  // as of the last menu frame
static bool g_scanFromRequest;    // the running F9 scan was asked for through the event
static ULONGLONG g_scanStartedAt;  // an F9 scan is running (tick count), 0 if not
static bool g_scanSeenRunning;     // and the game's isScanning flag has been seen set for it

static void write_status(const char* state, const char* reason, double seconds, bool fromRequest) {
    if (!g_statusPath[0]) return;
    std::string r;
    for (const char* c = reason ? reason : ""; *c; c++) {
        if (*c == '"' || *c == '\\') r += '\\';
        if ((unsigned char)*c >= 0x20) r += *c;
    }
    SYSTEMTIME t; GetSystemTime(&t);
    char buf[512];
    int n = snprintf(buf, sizeof buf,
                     "{\"state\": \"%s\", \"reason\": \"%s\", \"seconds\": %.1f, \"at\": \"%04d-%02d-%02dT%02d:%02d:%02d.%03dZ\", "
                     "\"source\": \"%s\", \"version\": \"%s\"}\n",
                     state, r.c_str(), seconds, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                     fromRequest ? "request" : "f9", kVersion);
    if (n <= 0 || n >= (int)sizeof buf) return;
    std::lock_guard<std::mutex> lk(g_statusMu);
    wchar_t tmp[MAX_PATH + 8];
    swprintf_s(tmp, L"%s.tmp", g_statusPath);
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, buf, (DWORD)n, &wrote, nullptr);
    CloseHandle(h);
    if (ok && wrote == (DWORD)n) MoveFileExW(tmp, g_statusPath, MOVEFILE_REPLACE_EXISTING);
    else DeleteFileW(tmp);
}

// Logs "F9: <log>" and, for the status file, gives the reason in words for the person asking.
static void refuse(bool fromRequest, const char* log, const char* reason) {
    logf("F9%s: %s", fromRequest ? " (requested)" : "", log);
    write_status("refused", reason, 0, fromRequest);
}

static DWORD WINAPI request_thread(void* evt) {
    for (;;) {
        if (WaitForSingleObject((HANDLE)evt, INFINITE) != WAIT_OBJECT_0) return 0;
        ULONGLONG t = GetTickCount64();
        ULONGLONG none = 0;
        if (!g_requestAt.compare_exchange_strong(none, t)) continue;  // one already waiting
        logf("rescan requested");
        Sleep(600);
        ULONGLONG mine = t;
        if (g_requestAt.compare_exchange_strong(mine, 0)) {
            bool online = g_lastSeenOnline.load();
            refuse(true, online ? "ignored (not on a menu; online, F9 only works in the lobby)" : "ignored (not on a menu)",
                   online ? "Go to the lobby screen" : "Go to the main menu or song select");
        }
    }
}

// Where song select was when F9 was pressed there: the game's end-of-scan step
// (SongSelect 0x244ea0, via the scan coroutine) puts it back at the top, and the
// scan re-sorts by the "Default Sort Filter" setting (SongList 0x2cb580).
struct SongSelectPlace { bool valid = false, haveSong = false; int row = 0, sort = -1; uint8_t checksum[16] = {}; };
static SongSelectPlace g_place;
static void save_song_select_place(Il2CppObject* menu);

static void try_hotkey_scan(bool fromRequest) {
    Il2CppObject* ss = find_song_scan();
    if (!ss) { refuse(fromRequest, "song scanner not found here", "Clone Hero's song scanner isn't ready yet"); return; }
    if (at<uint8_t>(ss, kSsIsScanning)) { refuse(fromRequest, "already scanning", "A scan is already running"); return; }
    bool online = online_client() != nullptr;
    if (online) {
        if (!g_onlineF9) { refuse(fromRequest, "online rescan is turned off (FST_ONLINE_F9=0)", "Online rescan is turned off (FST_ONLINE_F9=0)"); return; }
        Il2CppObject* sync = online_song_sync();
        if (sync && at<uint8_t>(sync, kSyncSending)) {
            refuse(fromRequest, "your song list is still being sent to the server; try again in a moment",
                   "Your song list is still being sent to the server; try again in a moment");
            return;
        }
        if (on_screen(at<Il2CppObject*>(ss, kSsSongSelect))) { refuse(fromRequest, "not in online song select, only in the lobby", "Go to the lobby screen"); return; }
    } else if (!on_screen(at<Il2CppObject*>(ss, kSsMainMenu)) && !on_screen(at<Il2CppObject*>(ss, kSsSongSelect))) {
        refuse(fromRequest, "only works on the main menu or song select", "Go to the main menu or song select");
        return;
    }
    Il2CppObject* container = at<Il2CppObject*>(ss, kSsContainer);
    if (!unity_alive(container)) { refuse(fromRequest, "scan screen missing", "Clone Hero's scanning screen isn't available here"); return; }
    if (online) {
        g_onlineResendDeadline = GetTickCount64() + 120000;
        const uint8_t* c = list_checksum();
        if (c) std::copy_n(c, sizeof g_checksumBefore, g_checksumBefore); else std::fill_n(g_checksumBefore, sizeof g_checksumBefore, 0);
        g_onlineScanPending = true;
    }
    Il2CppObject* routine = game_SongScanRoutine(ss, true, nullptr);
    Il2CppObject* co = game_StartCoroutine(ss, routine, nullptr);
    p_wbarrier(ss, (void**)((uint8_t*)ss + kSsCoroutine), co);
    game_SetActive(container, true, nullptr);
    *(uint8_t*)((uint8_t*)ss + kSsWaitForFinish) = 1;
    g_refreshPending = true;
    g_holdMenuMusic = !online && on_screen(at<Il2CppObject*>(ss, kSsSongSelect));
    if (g_holdMenuMusic) save_song_select_place(at<Il2CppObject*>(ss, kSsSongSelect));
    else g_place.valid = false;
    g_scanStartedAt = GetTickCount64();
    g_scanSeenRunning = at<uint8_t>(ss, kSsIsScanning) != 0;
    g_scanFromRequest = fromRequest;
    logf("F9%s: song scan started", fromRequest ? " (requested)" : "");
    write_status("scanning", "", 0, fromRequest);
}

// At the end of every scan the game tells the main menu's music player to play
// (MenuMusic, RVA 0x2ed6b0), because a scan normally runs from Settings on the
// main menu. After an F9 scan started in song select, that menu music would
// start behind song select and cut song previews short. So for that one call
// (the scan has finished, song select is still on screen) we skip it.
static constexpr uintptr_t RVA_MenuMusicPlay = 0x2ed6b0;  // void (MenuMusic*, MI*)
static const uint8_t kMenuMusicPlayPrologue[6] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x20};
using MenuMusicFn = void (*)(Il2CppObject*, void*);
static MenuMusicFn orig_MenuMusicPlay;

static void hk_MenuMusicPlay(Il2CppObject* self, void* mi) {
    if (g_holdMenuMusic) {
        Il2CppObject* ss = find_song_scan();
        if (ss && !at<uint8_t>(ss, kSsIsScanning)) {
            g_holdMenuMusic = false;
            if (on_screen(at<Il2CppObject*>(ss, kSsSongSelect))) { logf("F9: kept menu music off (still in song select)"); return; }
        }
    }
    orig_MenuMusicPlay(self, mi);
}

// For testing without a keyboard: FST_TEST_F9=<seconds> acts as one F9 press that long after start.
static ULONGLONG g_testF9At = [] {
    wchar_t v[16];
    return GetEnvironmentVariableW(L"FST_TEST_F9", v, 16) ? GetTickCount64() + 1000ull * _wtoi(v) : 0ull;
}();

// Every open menu runs BaseMenu.Update, including the pause menu during a song.
// A press is only acted on from MainMenu's or SongSelect's own Update; if
// neither picks it up within a quarter of a second, it's dropped.
static ULONGLONG g_f9PendingAt;
static void* g_mainMenuClass;
static void* g_songSelectClass;

static bool is_scan_menu(Il2CppObject* self) {
    void* k = self ? self->klass : nullptr;
    if (!k) return false;
    const char* n = il2cpp.class_get_name ? il2cpp.class_get_name(k) : nullptr;
    if (!n) return false;
    if (online_client()) {
        // Online: only the lobby screen, never song select, menus or the pause menu.
        return g_onlineF9 && !strcmp(n, "PlayerProfileMenu");
    }
    if (k == g_mainMenuClass || k == g_songSelectClass) return true;
    if (!strcmp(n, "MainMenu")) { g_mainMenuClass = k; return true; }
    if (!strcmp(n, "SongSelect")) { g_songSelectClass = k; return true; }
    return false;
}

// After an F9 scan the game's end-of-scan refresh doesn't rebuild what song
// select shows; re-entering song select does, in its OnEnable (RVA 0x2426a0):
//   if (!SongList.IsCurrent("Available")) {
//       entry  = SongList.At(menu.SelectedIndex());
//       SongList.Apply(Filter("Available", entry), "Available", false);
//       menu.RefreshView();                                     // vtable 0x358
//       menu.Select(entry is SongEntry ? SongList.IndexOf(entry) : 0, true);  // vtable 0x3c8
//   }
// We run exactly that block on the open song select, from the end of its
// Update. (Closing and reopening the menu instead cut song previews short:
// it kills the preview coroutine part way through.)
static constexpr uintptr_t RVA_SongListIsCurrent = 0x2caed0;   // bool (string, MI*)
static constexpr uintptr_t RVA_MenuSelectedIndex = 0x255900;   // int (BaseMenu*, MI*)
static constexpr uintptr_t RVA_SongListAt = 0x2c3270;          // object (int, MI*)
static constexpr uintptr_t RVA_SongListFilter = 0x9a210;       // object (string, object, MI*)
static constexpr uintptr_t RVA_SongListApply = 0x2c7fb0;       // void (object filter, string, bool, MI*)
static constexpr uintptr_t RVA_SongListIndexOf = 0x2c63a0;     // int (SongEntry*, MI*)
static constexpr uintptr_t RVA_StrAvailableSlot = 0x3ccdbf8;   // string literal "Available" (set once OnEnable has run)
static constexpr uintptr_t RVA_SongEntryTypeInfo = 0x3cea870;

static constexpr size_t kMenuScroll = 0x3c;     // BaseMenu: first visible item
static constexpr size_t kMenuRow = 0x40;        // BaseMenu: selected row on screen
static constexpr size_t kMenuMaxScroll = 0x44;  // BaseMenu: largest first-visible item

static bool is_instance_of(Il2CppObject* o, void* cls) {  // same check the game's code does
    if (!o || !cls) return false;
    uint8_t want = *((uint8_t*)cls + 0x130), have = *((uint8_t*)o->klass + 0x130);
    if (have < want || want == 0) return false;
    void** hier = *(void***)((uint8_t*)o->klass + 0xc8);
    return hier && hier[want - 1] == cls;
}

// Earlier in the same OnEnable (0x242819-0x242a3d), offline, song select sets
// its song count label:
//   label.text = Localizer.Instance.Get("Songs") + ": ";
//   label.text = label.text + string.Format("{0}", SongList.Count);
// The online branch ("{0}/{1}" with the server's count) isn't needed: FST never
// refreshes song select while online.
static constexpr uintptr_t RVA_LocalizerInstance = 0x133010;   // object (MI*)
static constexpr uintptr_t RVA_LocalizerGet = 0x132d70;        // string (object, string, MI*)
static constexpr uintptr_t RVA_StringConcat2 = 0x198b190;      // string (s0, s1, MI*)
static constexpr uintptr_t RVA_StringFormat1 = 0x198e5f0;      // string (fmt, object, MI*)
static constexpr uintptr_t RVA_SongListCount = 0x2c76a0;       // int (MI*)
static constexpr uintptr_t RVA_NetManagerIsOnline = 0x163b60;  // bool (CHNetManager*, MI*), as OnEnable checks it
static constexpr uintptr_t RVA_IntTypeInfo = 0x3ca9888;
static constexpr uintptr_t RVA_StrSongsSlot = 0x3cfe2e8;       // "Songs"
static constexpr uintptr_t RVA_StrColonSpaceSlot = 0x3d1d520;  // ": "
static constexpr uintptr_t RVA_StrFormat0Slot = 0x3d22440;     // "{0}"
static constexpr size_t kSongSelectCountLabel = 0x1e8;

static bool literal_is(uintptr_t slot, std::u16string_view want) {
    auto s = *(Il2CppString**)(g_base + slot);
    return s && std::u16string_view(s->chars, (size_t)s->length) == want;
}

static bool refresh_song_count_label(Il2CppObject* menu) {
    static auto value_box = (Il2CppObject * (*)(void*, void*))GetProcAddress(GetModuleHandleW(L"GameAssembly.dll"), "il2cpp_value_box");
    void* intClass = *(void**)(g_base + RVA_IntTypeInfo);
    if (!value_box || !intClass || !literal_is(RVA_StrSongsSlot, u"Songs") ||
        !literal_is(RVA_StrColonSpaceSlot, u": ") || !literal_is(RVA_StrFormat0Slot, u"{0}"))
        return false;
    void* netCls = *(void**)(g_base + RVA_NetManagerTypeInfo);
    void* netStatics = netCls ? at<void*>(netCls, 0xb8) : nullptr;
    Il2CppObject* net = netStatics ? at<Il2CppObject*>(netStatics, 0) : nullptr;
    if (!net || ((bool (*)(Il2CppObject*, void*))(g_base + RVA_NetManagerIsOnline))(net, nullptr)) return false;
    Il2CppObject* label = at<Il2CppObject*>(menu, kSongSelectCountLabel);
    Il2CppObject* loc = ((Il2CppObject * (*)(void*))(g_base + RVA_LocalizerInstance))(nullptr);
    if (!label || !loc) return false;
    auto concat = (Il2CppString * (*)(Il2CppString*, Il2CppString*, void*))(g_base + RVA_StringConcat2);
    uint8_t* lk = (uint8_t*)label->klass;
    auto set_text = *(void (**)(Il2CppObject*, Il2CppString*, void*))(lk + 0x558);
    auto get_text = *(Il2CppString * (**)(Il2CppObject*, void*))(lk + 0x548);
    Il2CppString* songs = ((Il2CppString * (*)(Il2CppObject*, Il2CppString*, void*))(g_base + RVA_LocalizerGet))(
        loc, *(Il2CppString**)(g_base + RVA_StrSongsSlot), nullptr);
    set_text(label, concat(songs, *(Il2CppString**)(g_base + RVA_StrColonSpaceSlot), nullptr), *(void**)(lk + 0x560));
    Il2CppString* cur = get_text(label, *(void**)(lk + 0x550));
    int32_t n = ((int32_t (*)(void*))(g_base + RVA_SongListCount))(nullptr);
    Il2CppObject* boxed = value_box(intClass, &n);
    Il2CppString* num = ((Il2CppString * (*)(Il2CppString*, Il2CppObject*, void*))(g_base + RVA_StringFormat1))(
        *(Il2CppString**)(g_base + RVA_StrFormat0Slot), boxed, nullptr);
    set_text(label, concat(cur, num, nullptr), *(void**)(lk + 0x560));
    logf("F9: song count updated (%d)", n);
    return true;
}

static constexpr uintptr_t RVA_SongListSort = 0x2c3df0;        // void (sorter, MI*); stores its index at statics+0x50
static constexpr uintptr_t RVA_SongListTypeInfo = 0x3cb5ab8;
static constexpr uintptr_t RVA_SongListTryGet = 0x2c88b0;       // bool (Checksum*, SongEntry** out, MI*)
static constexpr size_t kSlCurrentSort = 0x50, kSlSorters = 0x68;  // SongList statics
static constexpr size_t kSongEntryChecksum = 0x38;

static uint8_t* song_list_statics() {
    void* cls = *(void**)(g_base + RVA_SongListTypeInfo);
    return cls && at<int32_t>(cls, 0xe0) ? at<uint8_t*>(cls, 0xb8) : nullptr;
}

static void save_song_select_place(Il2CppObject* menu) {
    g_place = {};
    uint8_t* st = song_list_statics();
    if (!menu || !st) return;
    g_place.row = at<int32_t>(menu, kMenuRow);
    g_place.sort = at<int32_t>(st, kSlCurrentSort);
    int idx = ((int (*)(Il2CppObject*, void*))(g_base + RVA_MenuSelectedIndex))(menu, nullptr);
    Il2CppObject* entry = ((Il2CppObject * (*)(int, void*))(g_base + RVA_SongListAt))(idx, nullptr);
    if (is_instance_of(entry, *(void**)(g_base + RVA_SongEntryTypeInfo))) {
        std::copy_n((const uint8_t*)entry + kSongEntryChecksum, 16, g_place.checksum);
        g_place.haveSong = true;
    }
    g_place.valid = true;
}

// The song with the saved checksum in the rescanned library, if it's still there.
static Il2CppObject* saved_song() {
    if (!g_place.haveSong || !song_list_statics()) return nullptr;
    Il2CppObject* e = nullptr;
    auto tryGet = (bool (*)(const void*, Il2CppObject**, void*))(g_base + RVA_SongListTryGet);
    return tryGet(g_place.checksum, &e, nullptr) ? e : nullptr;
}

static void restore_sort() {
    uint8_t* st = song_list_statics();
    if (!g_place.valid || g_place.sort < 0 || !st || at<int32_t>(st, kSlCurrentSort) == g_place.sort) return;
    Il2CppObject* sorters = at<Il2CppObject*>(st, kSlSorters);
    if (!sorters || g_place.sort >= at<int32_t>(sorters, 0x18)) return;
    Il2CppObject* sorter = at<Il2CppObject*>(sorters, 0x20 + 8 * (size_t)g_place.sort);
    ((void (*)(Il2CppObject*, void*))(g_base + RVA_SongListSort))(sorter, nullptr);
    logf("F9: sort put back to the one in use before the scan");
}

static bool rebuild_song_select(Il2CppObject* menu) {
    auto avail = *(Il2CppString**)(g_base + RVA_StrAvailableSlot);
    if (!avail || std::u16string_view(avail->chars, (size_t)avail->length) != u"Available") return false;
    if (!refresh_song_count_label(menu)) logf("F9: couldn't update the song count; it updates next time song select opens");
    restore_sort();
    Il2CppObject* saved = saved_song();
    uint8_t* k = (uint8_t*)menu->klass;
    Il2CppObject* entry = saved;
    if (!((bool (*)(Il2CppString*, void*))(g_base + RVA_SongListIsCurrent))(avail, nullptr)) {
        if (!entry) {
            int idx = ((int (*)(Il2CppObject*, void*))(g_base + RVA_MenuSelectedIndex))(menu, nullptr);
            entry = ((Il2CppObject * (*)(int, void*))(g_base + RVA_SongListAt))(idx, nullptr);
        }
        Il2CppObject* filter = ((Il2CppObject * (*)(Il2CppString*, Il2CppObject*, void*))(g_base + RVA_SongListFilter))(avail, entry, nullptr);
        ((void (*)(Il2CppObject*, Il2CppString*, bool, void*))(g_base + RVA_SongListApply))(filter, avail, false, nullptr);
    }
    (*(void (**)(Il2CppObject*, void*))(k + 0x358))(menu, *(void**)(k + 0x360));
    int oldRow = g_place.valid ? g_place.row : -1;
    g_place.valid = false;
    int sel = 0;
    bool isSong = is_instance_of(entry, *(void**)(g_base + RVA_SongEntryTypeInfo));
    if (isSong) sel = ((int (*)(Il2CppObject*, void*))(g_base + RVA_SongListIndexOf))(entry, nullptr);
    if (!isSong || sel < 0 || oldRow < 0) {
        logf("F9: selected song not found after the scan; selection starts from the top");
        (*(void (**)(Il2CppObject*, int, bool, void*))(k + 0x3c8))(menu, sel, true, *(void**)(k + 0x3d0));
        return true;
    }
    // Select (BaseMenu slot 41, 0x254e00) puts the selection on row startScrollingTop.
    // After an F9 scan, keep it on the row it was on instead: same scroll arithmetic,
    // first visible item = sel - row, clamped to 0..max scroll (+0x44).
    (*(void (**)(Il2CppObject*, int, bool, void*))(k + 0x3c8))(menu, sel, false, *(void**)(k + 0x3d0));
    int maxScroll = at<int32_t>(menu, kMenuMaxScroll);
    int scroll = std::clamp(sel - oldRow, 0, std::max(maxScroll, 0));
    if (sel - scroll >= 0) {
        *(int32_t*)((uint8_t*)menu + kMenuScroll) = scroll;
        *(int32_t*)((uint8_t*)menu + kMenuRow) = sel - scroll;
    }
    (*(void (**)(Il2CppObject*, void*))(k + 0x188))(menu, *(void**)(k + 0x190));  // what Select(â€¦, true) runs
    return true;
}

static void refresh_song_select_if_done(Il2CppObject* self) {
    Il2CppObject* ss = find_song_scan();
    if (!ss || at<uint8_t>(ss, kSsIsScanning)) return;  // still scanning
    Il2CppObject* songSelect = at<Il2CppObject*>(ss, kSsSongSelect);
    if (g_onlineF9 && online_client()) { g_refreshPending = false; return; }  // online: leave song select alone
    if (!on_screen(songSelect)) { g_refreshPending = false; return; }  // it rebuilds when opened anyway
    if (self != songSelect) return;                                     // wait for song select's own Update
    g_refreshPending = false;
    if (rebuild_song_select(songSelect)) logf("F9: song list refreshed");
    else logf("F9: couldn't refresh the song list here; it updates next time song select opens");
}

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
    {0x8e00, 6, "send to peer", nullptr}, {0x8860, 6, "send to all except", nullptr},
    {0x91a0, 6, "send", nullptr}, {0x92e0, 5, "send (2)", nullptr}};
struct NetRecvHook { uintptr_t rva; const char* what; Pass3Fn orig; };
static NetRecvHook g_recvHooks[5] = {
    {0x82d0, "handler lookup", nullptr}, {0x8010, "dispatch A", nullptr}, {0x7ea0, "dispatch B", nullptr},
    {0x8680, "dispatch C", nullptr}, {0x8250, "dispatch D", nullptr}};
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
    {u8"Ê¾Ê¼Ê¸Ê»Ë€Ë€Ê²Ë€Ê¹ÊµË€", 27},
    {u8"ËÊ¹Ê½Ê»Ê¼Ê·Ê¸Ê»Ë€Ê²Ê½", 2},
    {u8"Ë€ËÊ²Ê³Ê¸Ê·Ê²Ê³Ë€Ê¿Ê½", 22},
    {u8"Ê»Ê´Ê»ÊµÊ²ÊµÊ´Ê¹Ê·Ë€Êº", 14},
    {u8"Ê¾Ê³ÊºÊ½ËÊ½Ê»Ê¶Ê½Ê¶Êµ", 7},
    {u8"Ê¼Ê¶Ê»Ê¹Ê¾Ê·Ê»Ê·Ê¾ËÊ¸", 25},
    {u8"Ê½Ê²Ê»ËÊ¿Ê¾ËÊ¸ÊµÊ²Ê¼", 18},
    {u8"Ê¾Ê¹ËÊ¹Ê²Ê¸Ê¸Ê¶Ê´ÊºÊº", 12},
    {u8"Ê¶Ê¿Ê·Ê³Ê¾Ê³Ê¶Ê¸Ê»ÊµÊ½", 24},
    {u8"ÊµÊ¹Ê¿Ê¸Ë€Ê¸ÊºÊ½Ê²Ê»Ê³", 1},
    {u8"Ê´Ê¶Ê´Ê²Ê½Ê¹Ê²Ê¿ÊµÊ²Ê¸", 26},
    {u8"Ê´ÊºÊ¼Ê¹Ê¸Ê³ËËËËÊ²", 17},
    {u8"Ê¹ÊºÊ¿Ê³Ê½Ê·ÊºÊ³Ê¹Ë€Ê¼", 16},
    {u8"Ê´ÊºÊ»Ê¿Ê½Ê»ÊµÊ²Ê·Ê´Ê³", 13},
    {u8"Ê¹Ê·Ê»ÊºÊ»Ê´ËÊ·Ê¿Ê·Ê¼", 20},
    {u8"Ê»ÊºÊ³ËÊ¹Ê²Ê´Ê»ËÊµË€", 28},
    {u8"Ê¾Ê¼ËÊ·ÊºÊµÊ³ÊºÊµÊ½Ë", 23},
    {u8"Ê»Ê¾ÊµÊµÊ·Ê¹Ê¸Ê¹Ê¼Ê·Ê¼", 9},
    {u8"ÊµÊ´Ë€ÊµÊºÊ¿Ê¹Ê¿Ê¾ÊºÊ¸", 19},
    {u8"Ê¶ÊºÊµË€Ê´Ê´ÊºÊ»Ê·Ê¾Ê»", 6},
    {u8"Ê»Ê¼Ê»Ê·Ê³Ê´ËÊ³Ê½ËÊ³", 3},
    {u8"Ê¿Ê¹Ê´ÊºÊ¹Ê»Ê´Ê½Ê´Ê¿Ê¿", 5},
    {u8"Ê·Ê¶Ê¼Ê½Ê¼Ê´ËÊ¿Ê·Ê·Ê¾", 4},
    {u8"ÊµÊ·Ê³Ê¹Ê¶Ê¾Ê³Ê´ÊºÊ¶Ë€", 21},
    {u8"Ê½ËÊ²Ê½ÊµÊ¸Ê¶Ê½Ê¹ËÊ¶", 10},
    {u8"Ê½Ë€Ê¸ËÊ¹Ê¿Ë€Ê³Ê¿Ê¶Ê¾", 11},
    {u8"Ê¸Ê³Ê»ÊµËÊµÊ¼Ê¿Ê·Ê·Ë", 8},
    {u8"ÊµÊ»Ê¸Ë€ËÊ¹Ê»Ê¿Ê¹Ê½Ê¹", 15},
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
// FST_BACKGROUND_FPS=<n> picks another cap; 0 turns this off.
static constexpr uintptr_t RVA_ApplyFrameRate = 0x3a1340;     // void (GlobalVariables*, bool forceVsync, MI*)
static constexpr uintptr_t RVA_SetVSyncCount = 0x288c4d0;     // void (int, MI*)
static constexpr uintptr_t RVA_GetVSyncCount = 0x288c460;     // int (MI*)
static constexpr uintptr_t RVA_SetTargetFrameRate = 0x28794f0; // void (int, MI*)
using ApplyFrameRateFn = void (*)(Il2CppObject*, bool, void*);
using SetIntFn = void (*)(int32_t, void*);
using GetIntFn = int32_t (*)(void*);
static ApplyFrameRateFn game_ApplyFrameRate;
static SetIntFn game_SetVSyncCount, game_SetTargetFrameRate;
static GetIntFn game_GetVSyncCount;
static int g_bgFps = -1;        // -1 = not worked out yet, 0 = off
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
    if (!game_ApplyFrameRate || background_fps() == 0) return;
    bool active = window_is_ours();
    if (!active) {
        int v = game_GetVSyncCount(nullptr);
        if (!g_bgCapped || v > 0) {
            if (!g_bgCapped) g_bgSavedVsync = v > 0;
            else g_bgSavedVsync = true;   // the game turned vsync back on while we were capping
            game_SetVSyncCount(0, nullptr);
            if (!g_bgCapped) logf("window inactive: capping at %d fps", g_bgFps);
            g_bgCapped = true;
        }
        game_SetTargetFrameRate(g_bgFps, nullptr);
    } else if (g_bgCapped) {
        g_bgCapped = false;
        void* cls = *(void**)(g_base + RVA_GlobalVariablesTypeInfo);
        void* statics = cls ? at<void*>(cls, 0xb8) : nullptr;
        Il2CppObject* gv = statics ? at<Il2CppObject*>(statics, 0x8) : nullptr;
        if (gv) game_ApplyFrameRate(gv, g_bgSavedVsync, nullptr);
        logf("window active again: game's frame settings restored (vsync forced: %s)", g_bgSavedVsync ? "yes" : "no");
    }
}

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
    background_frame_cap();
}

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

static Il2CppArray* fast_compute_hash(Il2CppObject* alg, Il2CppArray* data, int32_t offset, int32_t count, void* mi) {
    void* cls = g_byteArrayClass.load(std::memory_order_acquire);
    bool argsOk = data && offset == 0 && count >= 0 && (uintptr_t)count <= data->max_length;
    if (g_md5Off || !argsOk || (cls && data->obj.klass != cls)) return game_ComputeHash(alg, data, offset, count, mi);
    uint8_t digest[16];
    PfFile* pre = t_lastChart.get();
    if (cls && pre && pre->data.size() == (size_t)count &&
        memcmp(pre->data.data(), (uint8_t*)data + kArrayData, (size_t)count) == 0) {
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
static constexpr uintptr_t RVA_ChartStep = 0xc6e50;
static const uint8_t kChartStepPrologue[7] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x18};
static constexpr uintptr_t RVA_IsMidiChart = 0x327a20;         // bool (SongEntry*, MI*)
static constexpr uintptr_t RVA_FileCacheGet = 0x137bd0;        // ValueTuple<byte[],int>* (ret*, string path, MI*)
static constexpr uintptr_t RVA_ComputeChecksum = 0x3268f0;     // bool (SongEntry*, bool, MI*)
static constexpr uintptr_t RVA_SettingGet = 0x20d9310;         // bool (Setting*, MI*)
static constexpr uintptr_t RVA_SettingsTypeInfo = 0x3cb0ab8;   // static +0x1e0: "allow duplicate songs"
static constexpr uintptr_t RVA_LibraryTypeInfo = 0x3cb5ab8;
static constexpr uintptr_t RVA_TryGetByChecksum = 0x2c88b0;    // bool (Checksum*, SongEntry** out, MI*)
static constexpr uintptr_t RVA_ChecksumEquals = 0x20e0930;     // bool (Checksum*, Checksum*, MI*)
static constexpr uintptr_t RVA_StringConcat4 = 0x198a890;      // string (s0, s1, s2, s3, MI*)
static constexpr uintptr_t RVA_ListAdd = 0x2c5e830;            // void (List<T>*, T, MI*) shared generic
static constexpr uintptr_t RVA_ListStringAddMI = 0x3cd1188;    // MethodInfo* slot used by the chart step
static constexpr uintptr_t RVA_StrOpenParen = 0x3cd5b40;       // " (" literal slot
static constexpr uintptr_t RVA_StrCloseParen = 0x3cfb1e0;      // ")" literal slot
static constexpr uintptr_t RVA_ChartStepInit1 = 0x3f23be1;     // the step's metadata-init flags: set once it
static constexpr uintptr_t RVA_ChartStepInit2 = 0x3f23be2;     // has run (and resolved the slots above)
static constexpr int kMidCheck = 200;
// SongEntry fields
static constexpr size_t kSeTracks = 0x20, kSeFolder = 0x30, kSeChecksum = 0x38, kSeScores = 0x60, kSeLyrics = 0x90,
                        kSeForcePro = 0x92, kSeForceFive = 0x93, kSeIsEnc = 0xb2, kSeIsSng = 0xb3;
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

// The self-check's progress is kept in FST.midcheck next to the dll, so it carries over
// between game sessions: once kMidCheck charts of a type have matched with this FST
// version, later sessions (and small F9 rescans) skip straight to the native path. After
// that, one chart in kMidSpotCheck is still compared. A failure resets that count to 0.
static constexpr int kMidSpotCheck = 64;
static wchar_t g_midCheckPath[MAX_PATH];
static std::mutex g_midCheckMu;

// The folder walk's self-check (see hk_EnumerateFiles3) is kept there too: 1 once a
// walk of the Songs folders has matched the game's own walk with this FST version.
static std::atomic<int> g_walkSaved{-1};

static void mid_check_save() {
    if (!g_midCheckPath[0] || g_mid.checkAll || g_chart.checkAll) return;
    std::lock_guard<std::mutex> lk(g_midCheckMu);
    int m = std::min(g_mid.checked.load(), kMidCheck), c = std::min(g_chart.checked.load(), kMidCheck), w = g_walkPassed.load();
    bool sameM = g_mid.saved.exchange(m) == m, sameC = g_chart.saved.exchange(c) == c, sameW = g_walkSaved.exchange(w) == w;
    if (sameM && sameC && sameW) return;
    if (FILE* f = _wfopen(g_midCheckPath, L"w")) { fprintf(f, "FST %s .mid self-check %d .chart self-check %d folder walk %d\n", kVersion, m, c, w); fclose(f); }
}

static void mid_check_load() {
    if (!g_midCheckPath[0] || g_mid.checkAll || g_chart.checkAll) return;
    FILE* f = _wfopen(g_midCheckPath, L"r");
    if (!f) return;
    char ver[32] = {}; int m = 0, c = 0, w = 0;
    bool ok = fscanf(f, "FST %31s .mid self-check %d .chart self-check %d folder walk %d", ver, &m, &c, &w) >= 3 && !strcmp(ver, kVersion) && m >= 0 && c >= 0;
    fclose(f);
    if (!ok) return;
    g_walkPassed = w == 1; g_walkSaved = w == 1;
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
    BytesTuple bt{};
    BytesTuple* got = game_FileCacheGet(&bt, path, nullptr);  // the same cached bytes the game's step reads
    if (!got || !got->arr || got->count <= 0 || (uintptr_t)got->count > got->arr->max_length) return orig_ChartStep(scanner, song, mi);
    const uint8_t* bytes = (const uint8_t*)got->arr + kArrayData;
    size_t nBytes = (size_t)got->count;
    // The read-ahead workers have usually read this chart already: use their answer when it is
    // for these exact bytes (the chart just served to the game), else read it here.
    PfFile* pre = t_lastChart.get();
    bool usePre = pre && pre->scanned && pre->mid == isMid && pre->data.size() == nBytes && memcmp(pre->data.data(), bytes, nBytes) == 0;
    if (!usePre) {
        // .mid charts reach the file cache through a pooled read FST doesn't serve; the
        // read-ahead copy of the same path still has the answer and the MD5.
        if (Prefetch* pf = g_pf.load(std::memory_order_acquire); pf && t_inScanLoop) {
            if (auto f = pf_take(pf, path); f && f->scanned && f->mid == isMid && f->data.size() == nBytes &&
                                             memcmp(f->data.data(), bytes, nBytes) == 0) {
                t_lastChart = std::move(f);  // also lets the MD5 below reuse its digest
                pre = t_lastChart.get();
                usePre = true;
            }
        }
    }
    midscan::Result r = usePre ? pre->scan : isMid ? midscan::scan(bytes, nBytes) : chartscan::scan(bytes, nBytes);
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
        if (gameTracks != tracks || gameLyrics != r.lyrics || warned != r.vocalsWarn || (tracks == 0 && res)) {
            if (!k.off.exchange(true)) {
                k.checked = 0; mid_check_save();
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
    bool ok = game_ComputeChecksum(song, false, nullptr);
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
    uint64_t f0 = g_fast, s0 = g_slow, p0 = g_poolNonEmpty, m0 = g_md5Fast, g0 = g_getFast, o0 = g_getOrig;
    ULONGLONG t0 = GetTickCount64();
    struct Guard { ~Guard() { t_inScanLoop = false; t_snapWanted = false; pf_stop(); snap_free(); } } guard;
    uint64_t sl0 = g_snapListHits;
    uint64_t n0[2] = {g_mid.native, g_chart.native}, ga0[2] = {g_mid.game, g_chart.game}, u0[2] = {g_mid.unsure, g_chart.unsure}, d0[2] = {g_mid.dup, g_chart.dup}, w0[2] = {g_mid.warned, g_chart.warned}, pa0[2] = {g_mid.pre, g_chart.pre};
    t_inScanLoop = true;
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
    logf("full scan loop: %.1f s, pooled objects made fast %llu, via Activator %llu, non-empty pool lookups %llu, native MD5 %llu",
         (GetTickCount64() - t0) / 1000.0, (unsigned long long)(g_fast - f0), (unsigned long long)(g_slow - s0),
         (unsigned long long)(g_poolNonEmpty - p0), (unsigned long long)(g_md5Fast - m0));
    logf("pool Get: fast path %llu, game's Get %llu", (unsigned long long)(g_getFast - g0), (unsigned long long)(g_getOrig - o0));
    logf("folder listings from the snapshot: %llu", (unsigned long long)(g_snapListHits - sl0));
    if (g_countTypes) log_type_counts("this scan");
}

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
static void* hook_prologue(uint8_t*& nearMem, uint8_t* target, size_t len, void* detour) {
    uint8_t* tramp = nearMem; nearMem += 32;
    std::copy_n(target, len, tramp);  // len <= 16, the slot is 32 bytes
    tramp[len] = 0xE9;
    *(int32_t*)(tramp + len + 1) = (int32_t)((target + len) - (tramp + len + 5));
    uint8_t* relay = make_relay(nearMem, detour);
    uint8_t patch[16];
    patch[0] = 0xE9;
    *(int32_t*)(patch + 1) = (int32_t)(relay - (target + 5));
    for (size_t i = 5; i < len; i++) patch[i] = 0x90;
    write_code(target, patch, len);
    return tramp;
}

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
        static const uint8_t kPump[9] = {0x80, 0x79, 0x18, 0x00, 0x74, 0x07, 0x33, 0xd2, 0xe9};
        if (g_sendChunks == 0) {
            logf("faster song-list upload off (FST_SEND_CHUNKS=0)");
        } else if (memcmp(pump, kPump, sizeof kPump) == 0 &&
                   (uintptr_t)(pump + 13 + *(int32_t*)(pump + 9)) == g_base + RVA_SendHashChunk) {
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
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(inst, path, MAX_PATH);
        if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"FST.log");
        g_log = _wfsopen(path, L"w", _SH_DENYNO);  // readable while the game runs
        wcscpy_s(g_statusPath, path);
        if (wchar_t* slash = wcsrchr(g_statusPath, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - g_statusPath), L"FST.status");
        wcscpy_s(g_midCheckPath, g_statusPath);
        if (wchar_t* slash = wcsrchr(g_midCheckPath, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - g_midCheckPath), L"FST.midcheck");
        if (g_log) { fputc(0xEF, g_log), fputc(0xBB, g_log), fputc(0xBF, g_log); }  // UTF-8 BOM, so viewers don't garble non-English names
        logf("Faster Scanning Thing %s loaded", kVersion);
        if (HANDLE t = CreateThread(nullptr, 0, init_thread, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
