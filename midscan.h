// midscan.h: native "presence scan" of a notes.mid, for FST.
//
// Clone Hero's scan parses every chart into full note objects (DryWetMidi plus
// its own track readers) and then keeps only a few facts per song:
//   - for each instrument, which difficulties have at least one note,
//   - whether drums count as pro / five-lane (sets the ProDrums bits),
//   - whether the song has lyrics.
// This file works those out straight from the MIDI bytes. It is deliberately
// narrow: anything it hasn't been checked against the game for (unusual file
// layouts, malformed events, ambiguous cases) returns Fallback, and the caller
// lets the game parse that file itself.
//
// Rules (from test charts run in the CH Testbed copy; see research/scan-map.md §7):
//   - Format 1, header length 6, ticks-per-quarter division. The first track is
//     never an instrument.
//   - A track's instrument comes from its last Sequence/Track Name event (FF 03),
//     lower-cased, matched exactly (no trimming). The first track per instrument wins.
//   - A note is a note-on (velocity > 0) closed by a note-off, or a note-on with
//     velocity 0, on the same channel and note number. Unclosed notes don't count.
//   - Difficulty d (Easy..Expert) is present if any note falls in
//     [base-2, base+6] with base = 60, 72, 84, 96.
//   - Drums are pro if the drum track has any tom marker (110-112) or any
//     lane-5 note (65, 77, 89, 101); the flag covers every drum difficulty.
//   - Vocals never make a difficulty present. The "lyrics without matching vocal notes"
//     warning and the lyrics flag of warned songs: see the comments in scan().
//     On the first PART VOCALS track,
//     lyrics = true when a lyric (FF 05) or non-bracket text (FF 01) event is
//     strictly inside a phrase (note 105); false when the track has no lyric/text
//     events, no note 104 and no phrase 106. Anything else falls back (a lyric on
//     the phrase-start tick counted as *no* lyrics in one song, a phrase holding
//     only note 104 counted as lyrics in another).
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace midscan {

enum : int { kGuitar = 0, kBass = 1, kRhythm = 2, kGuitarCoop = 3, kGhlGuitar = 4, kGhlBass = 5, kDrums = 6, kKeys = 7,
             kProDrums = 9, kGhlRhythm = 10, kGhlCoop = 11, kVocals = 13, kGhlKeys = 14, kNone = -1 };

struct Result {
    bool ok = false;          // false: let the game parse this file
    const char* why = "";     // reason when !ok
    uint8_t diffs[16] = {};   // per instrument: bit d set if difficulty d has a note
    bool drumsPro = false;    // tom marker or lane-5 note in the drum track
    bool lyrics = false;
    bool hasVocals = false;   // a PART VOCALS track was used
    bool vocalsClean = false; // vocals: a lyric/text event comes after the first phrase and the first pitched
                              // note (36-84), so "lyrics without matching vocal notes" is not raised
    bool vocalsWarn = false;  // vocals: the game will list the song under that warning (see scan())
    // vocals details (diagnostics for the offline checker)
    int vocPhrases = 0, vocPitched = 0, vocLyrics = 0;
    bool vocPitchInPhrase = false;
};

// tracksAvailable as the game caches it (SongEntry+0x20), given the song.ini flags.
inline uint64_t tracks_available(const Result& r, bool iniProDrums, bool iniFiveLane) {
    uint64_t t = 0;
    for (int i = 0; i < 16; i++) {
        if (i == kVocals || i == kProDrums) continue;
        t |= (uint64_t)(r.diffs[i] & 0xF) << (i * 4);
    }
    if (r.drumsPro || iniProDrums || iniFiveLane) t |= (uint64_t)(r.diffs[kDrums] & 0xF) << (kProDrums * 4);
    return t;
}

namespace detail {

inline int instrument_of(const uint8_t* s, uint32_t n) {
    char buf[32];
    if (n == 0 || n >= sizeof buf) return kNone;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c >= 0x80) return -2;              // non-ASCII name: let the game decide
        buf[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
    }
    buf[n] = 0;
    static const struct { const char* name; int inst; } map[] = {
        {"part guitar", kGuitar}, {"t1 gems", kGuitar}, {"part bass", kBass}, {"part rhythm", kRhythm},
        {"part guitar coop", kGuitarCoop}, {"part guitar ghl", kGhlGuitar}, {"part bass ghl", kGhlBass},
        {"part drums", kDrums}, {"part drum", kDrums}, {"part keys", kKeys}, {"part rhythm ghl", kGhlRhythm},
        {"part guitar coop ghl", kGhlCoop}, {"part keys ghl", kGhlKeys}, {"part vocals", kVocals},
    };
    for (auto& m : map)
        if (strcmp(buf, m.name) == 0) return m.inst;
    return kNone;
}

struct Reader {
    const uint8_t* p; const uint8_t* end;
    bool vlq(uint32_t& v) {
        v = 0;
        for (int i = 0; i < 4; i++) {
            if (p >= end) return false;
            uint8_t b = *p++;
            v = (v << 7) | (b & 0x7F);
            if (!(b & 0x80)) return true;
        }
        return false;  // longer than 4 bytes
    }
};

// One pass over a track chunk. Collects its name and, if wanted, the completed
// notes (bitset by note number) and vocal info.
struct TrackInfo {
    int inst = kNone;
    bool nameBad = false;
    uint64_t notes[2] = {};            // completed note numbers
    // vocals
    bool lyricInPhrase = false;        // a lyric/text event strictly inside a phrase-105 note
    bool anyText = false;              // any lyric (FF 05) or text (FF 01) event at all
    bool unsure = false;               // phrase 106, note 104, or only bracketed text inside a phrase
    bool matchedLyric = false;         // a lyric on the same tick as a pitched note-on, strictly inside a phrase
    int nPhr = 0, nPitch = 0, nLyrPlain = 0;
    bool sawPhraseOn = false, sawPitchOn = false;
    bool textAfterBoth = false;        // a lyric/text event after the first phrase note-on and the first
                                       // pitched note-on, in file order: the game doesn't warn then
    bool pitchInPhrase = false;        // a pitched note-on strictly inside a phrase
};

inline const char* walk(const uint8_t* p, const uint8_t* end, bool collect, TrackInfo& ti) {
    Reader r{p, end};
    uint8_t status = 0;
    uint64_t tick = 0;
    uint16_t open[16][128];             // pending note-ons per channel/note
    uint64_t openTick105 = 0; int open105 = 0;
    // phrases and lyric ticks, kept small: real vocal tracks have a few hundred of each
    // scratch for vocal tracks, allocated once per thread on first use (only a pointer lives in TLS)
    struct Scratch { uint64_t phrS[4096], phrE[4096], lyr[8192]; bool lyrBracketText[8192]; uint64_t pitchOn[65536]; };
    static thread_local Scratch* sc = nullptr;
    if (collect && !sc) sc = new Scratch;
    uint64_t* phrS = collect ? sc->phrS : nullptr; uint64_t* phrE = collect ? sc->phrE : nullptr;
    uint64_t* lyr = collect ? sc->lyr : nullptr; bool* lyrBracketText = collect ? sc->lyrBracketText : nullptr;
    uint64_t* pitchOn = collect ? sc->pitchOn : nullptr;
    int nPitch = 0;
    int nPhr = 0, nLyr = 0;
    if (collect) memset(open, 0, sizeof open);
    const uint8_t* lastName = nullptr; uint32_t lastNameLen = 0;
    bool sawEot = false;
    while (r.p < r.end) {
        if (sawEot) return "data after End Of Track";
        uint32_t delta;
        if (!r.vlq(delta)) return "bad delta";
        tick += delta;
        if (r.p >= r.end) return "truncated event";
        uint8_t b = *r.p;
        if (b & 0x80) { r.p++; }
        else if (status == 0) return "running status without status";
        else b = status;
        if (b < 0xF0) {
            status = b;
            int nData = ((b & 0xF0) == 0xC0 || (b & 0xF0) == 0xD0) ? 1 : 2;
            if (r.end - r.p < nData) return "truncated channel event";
            uint8_t d1 = r.p[0], d2 = nData > 1 ? r.p[1] : 0;
            if ((d1 | d2) & 0x80) return "data byte above 0x7F";
            r.p += nData;
            if (!collect) continue;
            int kind = b & 0xF0, ch = b & 0x0F;
            bool on = kind == 0x90 && d2 > 0, off = kind == 0x80 || (kind == 0x90 && d2 == 0);
            if (on) {
                if (open[ch][d1] < 0xFFFF) open[ch][d1]++;
                if (d1 == 105) ti.sawPhraseOn = true;
                if (d1 >= 36 && d1 <= 84) ti.sawPitchOn = true;
                if (d1 == 105 && open105++ == 0) openTick105 = tick;
                if (d1 == 106 || d1 == 104) ti.unsure = true;
                if (d1 >= 36 && d1 <= 84) {  // recorded for every track; only used for vocals
                    if (nPitch == 65536) ti.unsure = true;  // vocals that big: let the game decide
                    else pitchOn[nPitch++] = tick;
                }
            } else if (off && open[ch][d1]) {
                open[ch][d1]--;
                ti.notes[d1 >> 6] |= 1ull << (d1 & 63);
                if (d1 == 105 && open105 > 0 && --open105 == 0) {
                    if (nPhr == 4096) return "too many phrases";
                    phrS[nPhr] = openTick105; phrE[nPhr] = tick; nPhr++;
                }
            }
        } else if (b == 0xFF) {
            // running status survives meta and sysex events here; the game accepts files
            // that rely on this (135 in the test library, all matched with this rule)
            if (r.p >= r.end) return "truncated meta";
            uint8_t type = *r.p++;
            uint32_t len;
            if (!r.vlq(len)) return "bad meta length";
            if ((size_t)(r.end - r.p) < len) return "meta past chunk end";
            if (type == 0x03) { lastName = r.p; lastNameLen = len; }
            else if (type == 0x2F) sawEot = true;
            else if (collect && (type == 0x05 || type == 0x01)) {
                if (nLyr == 8192) return "too many lyrics";
                lyrBracketText[nLyr] = type == 0x01 && len > 0 && r.p[0] == '[';
                lyr[nLyr++] = tick;
                ti.anyText = true;
                if (ti.sawPhraseOn && ti.sawPitchOn) ti.textAfterBoth = true;
            }
            r.p += len;
        } else if (b == 0xF0 || b == 0xF7) {
            uint32_t len;
            if (!r.vlq(len)) return "bad sysex length";
            if ((size_t)(r.end - r.p) < len) return "sysex past chunk end";
            r.p += len;
        } else {
            return "undefined status byte";
        }
    }
    if (lastName) {
        int inst = instrument_of(lastName, lastNameLen);
        if (inst == -2) { ti.nameBad = true; inst = kNone; }
        ti.inst = inst;
    }
    if (collect) {
        if (open105) ti.unsure = true;  // a phrase that never ends
        ti.nPhr = nPhr; ti.nPitch = nPitch;
        for (int i = 0; i < nLyr; i++) if (!lyrBracketText[i]) ti.nLyrPlain++;
        for (int j = 0; j < nPhr && !ti.pitchInPhrase; j++)
            for (int k = 0; k < nPitch && pitchOn[k] < phrE[j]; k++)
                if (pitchOn[k] > phrS[j]) { ti.pitchInPhrase = true; break; }
    }
    if (collect && nLyr && nPhr) {
        for (int i = 0; i < nLyr; i++)
            for (int j = 0; j < nPhr; j++)
                if (lyr[i] > phrS[j] && lyr[i] < phrE[j]) {
                    if (lyrBracketText[i]) { ti.unsure = true; continue; }
                    ti.lyricInPhrase = true;
                    if (!ti.matchedLyric)  // pitched note-on ticks are in file order, so sorted
                        for (int k = 0; k < nPitch && pitchOn[k] <= lyr[i]; k++)
                            if (pitchOn[k] == lyr[i]) { ti.matchedLyric = true; break; }
                }
    }
    return nullptr;
}

}  // namespace detail

inline Result scan(const uint8_t* data, size_t size) {
    Result res;
    auto fail = [&](const char* why) { res.ok = false; res.why = why; return res; };
    auto be32 = [](const uint8_t* q) { return (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3]; };
    auto be16 = [](const uint8_t* q) { return (uint16_t)(q[0] << 8 | q[1]); };
    if (size < 14 || memcmp(data, "MThd", 4) != 0) return fail("no MThd header");
    if (be32(data + 4) != 6) return fail("header length not 6");
    if (be16(data + 8) != 1) return fail("not format 1");
    uint16_t ntrks = be16(data + 10), division = be16(data + 12);
    if (division == 0 || (division & 0x8000)) return fail("division 0 or SMPTE");
    const uint8_t* p = data + 14; const uint8_t* end = data + size;
    bool seen[16] = {};
    bool anyNameBad = false;
    for (uint32_t t = 0; t < ntrks; t++) {
        if (end - p < 8) return fail("fewer track chunks than the header says");
        if (memcmp(p, "MTrk", 4) != 0) return fail("chunk is not MTrk");
        uint32_t len = be32(p + 4);
        if ((size_t)(end - p - 8) < len) return fail("chunk length past end of file");
        const uint8_t* body = p + 8; p = body + len;
        if (t == 0) {
            detail::TrackInfo ti;
            if (const char* e = detail::walk(body, p, false, ti)) return fail(e);
            continue;
        }
        // first pass: just the name, so tracks we don't use are only validated
        detail::TrackInfo ti;
        if (const char* e = detail::walk(body, p, false, ti)) return fail(e);
        if (ti.nameBad) anyNameBad = true;
        if (ti.inst == kNone || seen[ti.inst]) continue;
        seen[ti.inst] = true;
        detail::TrackInfo full;
        if (const char* e = detail::walk(body, p, true, full)) return fail(e);
        if (ti.inst == kVocals) {
            res.hasVocals = true;
            // Only the clear cases are decided here (checked against the user's library):
            // a lyric strictly inside a phrase -> lyrics; no text, no 104/106 at all -> no lyrics.
            // The warning, from test charts run with FST's readers off (rounds 1-8) and a full
            // library scan: the game doesn't warn when some lyric/text event (any text) comes after
            // both the first phrase note-on (105) and the first pitched note-on (36-84, velocity > 0)
            // in file order; a lyric written before its note on the same tick doesn't count.
            res.vocalsClean = full.textAfterBoth;
            // Otherwise it warns. Tracks with phrase 106, note 104, a phrase that never ends or a
            // bracketed text inside a phrase fall back to the game.
            res.vocalsWarn = !res.vocalsClean && !full.unsure;
            if (res.vocalsWarn) {
                // Warned songs are re-read by the game's "non validated" parser, whose lyrics flag
                // is: a phrase (105) and no completed pitched note (test charts v6-*, mv-*).
                bool completedPitched = false;
                for (int n = 36; n <= 84; n++) if (full.notes[n >> 6] >> (n & 63) & 1) { completedPitched = true; break; }
                res.lyrics = full.nPhr > 0 && !completedPitched;
                res.vocPhrases = full.nPhr; res.vocPitched = full.nPitch; res.vocLyrics = full.nLyrPlain;
                continue;
            }
            res.vocPhrases = full.nPhr; res.vocPitched = full.nPitch; res.vocLyrics = full.nLyrPlain; res.vocPitchInPhrase = full.pitchInPhrase;
            if (full.lyricInPhrase) res.lyrics = true;
            else if (!full.anyText && !full.unsure) res.lyrics = false;
            else return fail("vocals: lyrics not clear-cut");
            continue;
        }
        uint8_t m = 0;
        for (int d = 0; d < 4; d++) {
            int base = 60 + 12 * d;
            for (int n = base - 2; n <= base + 6; n++)
                if (full.notes[n >> 6] >> (n & 63) & 1) { m |= 1 << d; break; }
        }
        res.diffs[ti.inst] = m;
        if (ti.inst == kDrums) {
            for (int n : {110, 111, 112, 65, 77, 89, 101})
                if (full.notes[n >> 6] >> (n & 63) & 1) res.drumsPro = true;
        }
    }
    if (p != end) return fail("data after the last track chunk");
    if (anyNameBad) return fail("non-ASCII track name");
    res.ok = true;
    return res;
}

}  // namespace midscan
