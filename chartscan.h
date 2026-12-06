// chartscan.h: native "presence scan" of a notes.chart, for FST.
//
// Like midscan.h, but for .chart: works out which difficulties each instrument
// has, whether drums count as pro, and whether the song has lyrics, straight
// from the text. It only accepts files laid out the way it has been checked
// against the game; anything else returns ok = false and the game reads it.
//
// Rules (research/scan-map.md §7):
//   - Sections are [Name] then { ... }. Instrument sections are case-sensitive
//     {Easy,Medium,Hard,Expert} + {Single, DoubleGuitar, DoubleBass, DoubleRhythm,
//     Drums, Keyboard, GHLGuitar, GHLBass, GHLRhythm, GHLCoop, GHLKeys}; the first
//     section of a name wins.
//   - Guitar-type tracks: N 0-4 and N 7 are notes; GHL tracks also N 8. Drums: N 0-5
//     and N 32; N 5 or a cymbal flag N 66-68 anywhere in a drum section makes drums
//     pro (chart-wide).
//   - Lyrics: a non-blank "lyric ..." event or any "phrase_start..."/"phrase_end..."
//     event in [Events] (see the comment in scan()).
//   - Unknown sections are skipped whole.
//   - Corrupt (left to the game): no/zero Resolution, ticks out of order, garbage
//     lines, a missing "}", tabs or missing spaces around "=", negative ticks, B 0,
//     an unquoted event in [Events].
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <string>
#include "midscan.h"

namespace chartscan {

using midscan::Result;

namespace detail {

struct Line { const char* p; const char* e; };

inline bool next_line(const char*& p, const char* end, Line& l) {
    if (p >= end) return false;
    const char* s = p;
    while (p < end && *p != '\n') p++;
    const char* e = p;
    if (p < end) p++;
    if (e > s && e[-1] == '\r') e--;
    while (s < e && (*s == ' ' || *s == '\t')) s++;   // indentation
    while (e > s && (e[-1] == ' ')) e--;               // trailing spaces
    l = {s, e};
    return true;
}

inline bool eq(const Line& l, const char* lit) {
    size_t n = std::char_traits<char>::length(lit);
    return (size_t)(l.e - l.p) == n && memcmp(l.p, lit, n) == 0;
}

// unsigned decimal; returns false for empty, sign, or overflow past 2^62
inline bool parse_u(const char*& p, const char* e, uint64_t& v) {
    if (p >= e || *p < '0' || *p > '9') return false;
    v = 0;
    while (p < e && *p >= '0' && *p <= '9') {
        v = v * 10 + (uint64_t)(*p - '0');
        if (v > (1ull << 62)) return false;
        p++;
    }
    return true;
}

// instrument index and difficulty for a section name, or -1
inline int instrument_of(const char* p, size_t n, int& diff) {
    static const char* diffs[4] = {"Easy", "Medium", "Hard", "Expert"};
    static const struct { const char* name; int inst; bool drums; } insts[] = {
        {"Single", midscan::kGuitar, false}, {"DoubleGuitar", midscan::kGuitarCoop, false},
        {"DoubleBass", midscan::kBass, false}, {"DoubleRhythm", midscan::kRhythm, false},
        {"Drums", midscan::kDrums, true}, {"Keyboard", midscan::kKeys, false},
        {"GHLGuitar", midscan::kGhlGuitar, false}, {"GHLBass", midscan::kGhlBass, false},
        {"GHLRhythm", midscan::kGhlRhythm, false}, {"GHLCoop", midscan::kGhlCoop, false},
        {"GHLKeys", midscan::kGhlKeys, false}};
    for (int d = 0; d < 4; d++) {
        size_t dl = std::char_traits<char>::length(diffs[d]);
        if (n <= dl || memcmp(p, diffs[d], dl) != 0) continue;
        for (auto& i : insts) {
            size_t il = std::char_traits<char>::length(i.name);
            if (n - dl == il && memcmp(p + dl, i.name, il) == 0) { diff = d; return i.inst; }
        }
    }
    return -1;
}

inline bool is_ghl(int inst) {
    return inst == midscan::kGhlGuitar || inst == midscan::kGhlBass || inst == midscan::kGhlRhythm ||
           inst == midscan::kGhlCoop || inst == midscan::kGhlKeys;
}

}  // namespace detail

inline Result scan(const uint8_t* data, size_t size) {
    using namespace detail;
    Result res;
    auto fail = [&](const char* why) { res.ok = false; res.why = why; return res; };
    const char* p = (const char*)data; const char* end = p + size;
    if (size >= 3 && memcmp(p, "\xEF\xBB\xBF", 3) == 0) p += 3;
    else if (size >= 2 && (memcmp(p, "\xFF\xFE", 2) == 0 || memcmp(p, "\xFE\xFF", 2) == 0)) return fail("UTF-16");
    for (const char* q = p; q + 2 < end; q++)
        if ((uint8_t)q[0] == 0xEF && (uint8_t)q[1] == 0xBF && (uint8_t)q[2] == 0xBD) return fail("contains U+FFFD");
    if (memchr(p, 0, (size_t)(end - p))) return fail("NUL byte");

    bool seen[16][4] = {};
    bool haveResolution = false, anySong = false;
    Line l;
    while (next_line(p, end, l)) {
        if (l.p == l.e) continue;  // blank line between sections
        if (*l.p != '[' || l.e[-1] != ']') return fail("text outside a section");
        const char* name = l.p + 1; size_t nameLen = (size_t)(l.e - l.p - 2);
        enum { kSong, kSync, kEvents, kInst, kOther } kind = kOther;
        if (nameLen == 4 && _strnicmp(name, "Song", 4) == 0) kind = kSong;
        else if (nameLen == 9 && memcmp(name, "SyncTrack", 9) == 0) kind = kSync;
        else if (nameLen == 6 && memcmp(name, "Events", 6) == 0) kind = kEvents;
        int diff = 0, inst = -1;
        if (kind == kOther) { inst = instrument_of(name, nameLen, diff); if (inst >= 0) kind = kInst; }
        // unknown sections (and [ExpertDoubleDrums], [ExpertVocals], ...): the game skips them
        // whole, garbage lines and ticks out of order included (test charts c3-unk-*)
        bool use = kind == kInst && !seen[inst][diff];
        if (kind == kInst && seen[inst][diff]) return fail("section twice");
        if (kind == kInst) seen[inst][diff] = true;
        if (kind == kSong) { if (anySong) return fail("[Song] twice"); anySong = true; }
        if (!next_line(p, end, l) || !eq(l, "{")) return fail("no { after section name");
        uint64_t lastTick = 0;
        bool closed = false;
        if (kind == kOther) {
            while (next_line(p, end, l))
                if (eq(l, "}")) { closed = true; break; }
            if (!closed) return fail("missing }");
            continue;
        }
        while (next_line(p, end, l)) {
            if (eq(l, "}")) { closed = true; break; }
            if (l.p == l.e) continue;  // blank lines inside a section are fine
            const char* q = l.p; const char* e = l.e;
            if (kind == kSong) {
                // key = value
                const char* k = q;
                while (q < e && *q != ' ' && *q != '=' && *q != '\t') q++;
                if (q == k || e - q < 3 || memcmp(q, " = ", 3) != 0) return fail("bad [Song] line");
                size_t kl = (size_t)(q - k); q += 3;
                if (kl == 10 && memcmp(k, "Resolution", 10) == 0) {
                    uint64_t v;
                    if (!parse_u(q, e, v) || q != e || v == 0) return fail("bad Resolution");
                    haveResolution = true;
                }
                continue;
            }
            uint64_t tick;
            if (!parse_u(q, e, tick)) return fail("line doesn't start with a tick");
            if (e - q < 3 || memcmp(q, " = ", 3) != 0) return fail("no ' = ' after tick");
            q += 3;
            if (tick < lastTick) return fail("ticks out of order");
            lastTick = tick;
            const char* t = q;
            while (q < e && *q != ' ') q++;
            size_t tl = (size_t)(q - t);
            if (q < e) q++;  // the space
            if (kind == kSync) {
                if (!((tl == 1 && (*t == 'B' || *t == 'A')) || (tl == 2 && t[0] == 'T' && t[1] == 'S')))
                    return fail("unknown [SyncTrack] event");
                uint64_t v;
                if (!parse_u(q, e, v)) return fail("bad [SyncTrack] value");
                if (v == 0 && *t != 'A') return fail("B 0 or TS 0");  // B 0 makes the chart corrupt
                if (tl == 2 && q < e) { if (*q++ != ' ' || !parse_u(q, e, v) || v > 6) return fail("bad TS"); }
                if (q != e) return fail("bad [SyncTrack] line");
                continue;
            }
            if (kind == kEvents) {
                if (tl != 1 || *t != 'E') return fail("not an E line in [Events]");
                if (e - q < 2 || *q != '"' || e[-1] != '"') return fail("unquoted event");
                const char* s = q + 1; size_t sl = (size_t)(e - 1 - s);
                // Test charts c3-ev-*: "lyric " + text counts unless the text is empty or only
                // spaces; "lyric", "lyric=x", "lyrics x", "Lyric x" don't count. Anything starting
                // with "phrase_start" or "phrase_end" (case-sensitive) counts.
                if (sl >= 6 && memcmp(s, "lyric ", 6) == 0) {
                    bool blank = true, tab = false;
                    for (const char* y = s + 6; y < s + sl; y++) {
                        if (*y == 9) tab = true;  // tab
                        else if (*y != ' ') { blank = false; break; }
                    }
                    if (blank && tab) return fail("lyric of tabs");
                    if (!blank) res.lyrics = true;
                } else if ((sl >= 12 && memcmp(s, "phrase_start", 12) == 0) || (sl >= 10 && memcmp(s, "phrase_end", 10) == 0)) {
                    res.lyrics = true;  // the game counts vocal phrase markers as lyrics too
                }
                continue;
            }
            // instrument section
            if (tl == 1 && (*t == 'N' || *t == 'S')) {
                uint64_t n, len;
                if (!parse_u(q, e, n)) return fail("bad note number");
                if (q < e) { if (*q++ != ' ' || !parse_u(q, e, len)) return fail("bad note length"); }
                if (q != e) return fail("bad note line");
                if (!use || *t != 'N') continue;
                bool drums = inst == midscan::kDrums;
                bool counts = drums ? (n <= 5 || n == 32) : is_ghl(inst) ? (n <= 4 || n == 7 || n == 8) : (n <= 4 || n == 7);
                if (counts) res.diffs[inst] |= (uint8_t)(1 << diff);
                if (drums && (n == 5 || (n >= 66 && n <= 68))) res.drumsPro = true;
            } else if (tl == 1 && *t == 'E') {
                continue;  // solo / soloend etc.
            } else {
                return fail("unknown track event");
            }
        }
        if (!closed) return fail("missing }");
    }
    if (!anySong || !haveResolution) return fail("no Resolution");
    res.ok = true;
    return res;
}

}  // namespace chartscan
