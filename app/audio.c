/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The tracks' sound (app.c includes this): each deck with a track plays its MP3 file, as a player does, following its
 * deck: the playhead (deck_position) is the truth and the sound keeps to it, with the pitch (as on vinyl; with master
 * tempo the key kept: mt_render's grains), the jumps (cue, beat jump, memory points) and the loops.
 *
 * A voice per deck, made when a track loads there (about 70 KB of the heap: a window of the file, the decoder and a
 * ring of sound), kept for the next track. The file comes from the USB drive (fat_read, SEQ on) or from the computer
 * (pcdrive.c's "O" and "G", SEQ off; tools/fm1_drive.py may convert it to MP3 first). minimp3 decodes it in the main
 * loop (and in plat_yield's waits: app_yield) into the ring; the render (the audio interrupt) reads the ring at the
 * deck's speed, interpolated, into the output, the decks added.
 *
 * The ring holds the sound in the order it will be played, not the file's: the decoder follows the deck's loop (at its
 * end it goes on from its start), so a loop plays without a gap, and a list of segments says which sample of the file
 * each part of the ring is. The main loop compares where the render is with where the deck is: off by more than
 * AU_JUMP_MS (a jump), the ring is cut and the decoder sent there; a little off, the speed is nudged. A loop set or
 * left cuts the ring a little ahead of the render, and the decoder takes up the new course from there.
 *
 * Positions inside are "stream samples": the decoder's output from the first frame of sound. The track's 0 (rekordbox's,
 * which its beat grid and cues count from) is that frame's first sample, the encoder's delay NOT taken off; but in a
 * file with a valid LAME tag rekordbox counts the tag's frame too, so its 0 is a frame earlier (v->delay = -spf).
 * Measured on a drive of 1555 tracks (the beats' onsets against PQTZ): LAME-tagged files 26 ms (1152 samples) from the
 * rest (Lavc / Lavf / "Lame" / no tag), which sit at 0. Taking the LAME delay off, as ffmpeg does, played them 51 ms
 * late against their grid. */

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#define MINIMP3_ONLY_MP3
static void *au_scratch;                 /* minimp3's scratch, one for all voices (main loop only) */
#define MINIMP3_SCRATCH_GET() ((mp3dec_scratch_t *)au_scratch)
#define MINIMP3_SCRATCH_PUT(p) ((void)(p))
#include "minimp3.h"

#define AU_VOICES 2                     /* (the decks: LK_DECKS) */
#define AU_IN 24576u                     /* the file's window at least: ~1.2 s at 160 kb/s, 0.6 s at 320 */
#define AU_IN_BIG 40960u                 /* and at most, when the heap has room left for the rest (WiFi): 1 s at 320 */
#define AU_HEAP_SPARE 98304u             /* the room that must stay free after the bigger window */
#define AU_RING 8192u                    /* the ring, stereo frames (~186 ms at 44.1 kHz) */
#define AU_MASK (AU_RING - 1u)
#define AU_SEGS 8
#define AU_JUMP_MS 30                    /* the render this far from the deck: a jump */
#define AU_LAT 512u                      /* the output's delay (frames): the render plays this far ahead of the deck */
#define AU_CUT 2048u                     /* a new course (loop set or left) from this far ahead of the render */
#define AU_OFFSET_MS 0                   /* the sound against the grid: + plays later */
#define AU_BACK 1536u                    /* ring frames kept behind the render (master tempo reads back) */
#define MT_H 512                         /* master tempo: a grain every MT_H frames, 2 x MT_H long */
#define MT_S 256                         /* the search around the render's place, frames */
#define MT_L 64                          /* the points compared (every other frame) */

enum { AU_OFF, AU_OPENING, AU_PROBE, AU_HEAD, AU_READY, AU_FAILED, AU_ASK };   /* (AU_ASK: the open not asked yet) */

typedef struct {
    uint8_t state, src;                  /* src 0: the USB drive (lib.fs); 1: the computer */
    uint8_t h;                           /* the computer's handle */
    uint8_t reading, eof, dec_sync, lp_on, busy;
    fat_file_t f;
    uint32_t size, audio_off, audio_end; /* the file; its first frame of sound; the end (an ID3v1 tag off) */
    uint32_t hz, spf, nframes;           /* sample rate, samples a frame, frames (0: not known) */
    int32_t delay;                       /* the track's 0 in stream samples (0, or -spf: a LAME tag) */
    float fbytes;                        /* a frame's bytes, on average */
    uint8_t toc[100], has_toc;           /* a VBR file's table (Xing) */
    uint32_t xing_bytes;
    /* the window: the file's bytes in_off .. in_off + in_n */
    uint8_t *in;
    uint32_t in_cap;                     /* its size: AU_IN, or AU_IN_BIG with the heap to spare */
    uint32_t in_off, in_n, rd, want;     /* rd: the next frame's offset; want: a read's bytes */
    /* the decoder */
    mp3dec_t *dec;
    uint32_t dec_s, skip_to;             /* the next frame's first stream sample; those before skip_to dropped */
    uint32_t lp_s, lp_e;                 /* the loop it follows, stream samples */
    /* the ring, in playing order: w written, r the render's (frames, counting on), rf its fraction (Q16) */
    int16_t *ring;
    volatile uint32_t w, r, rf, step;
    volatile uint8_t run;
    volatile uint8_t mt, mt_reset;       /* master tempo on (the main loop's); grains begun anew (a cut) */
    volatile uint32_t sstep;             /* the file's own speed (Q16): hz / 44100 */
    uint32_t g_r[2], g_f[2];             /* the render's: two grains, where each reads (ring frame, fraction) */
    uint8_t g_on[2], g_cur;
    uint32_t g_ph;
    int32_t eq_s[2][12], sv_lo[2], sv_bd[2];  /* the mixer's channel (mixer.c): the EQ's and the filter's state, L / R */
    struct {
        uint32_t at, s;                  /* from ring frame at on: stream sample s on */
    } seg[AU_SEGS];
    uint8_t nseg;
    uint16_t fade_in;                    /* after a jump: the frames still to fade in (au_declick) */
    float err;                           /* the render against the deck, averaged (stream samples) */
    uint32_t gen;                        /* the deck's track */
    char why[20];
    char path[PDB_FILE];                 /* the file, on the computer (asked again while it does not answer) */
    uint32_t ask_ms;
    uint8_t feeding;                     /* inside its own drive read (au_feed): au_idle may still decode it */
    uint32_t bad_ms, bad_next;           /* the drive's reads failing since (0: fine); the next try */
} au_t;

static au_t *au;
/* the mixer's channels as the render takes them (mixer.c sets them; a voice per channel) */
typedef struct {
    volatile int32_t gain;               /* fader x crossfader, Q12 */
    volatile int32_t eq[3];              /* low, mid, high, Q12 (4096: 0 dB; 0: killed) */
    volatile int32_t ff;                 /* the filter's frequency, Q12 (2 sin(pi fc / fs)) */
    volatile int8_t fmode;               /* -1 low-pass, 1 high-pass, 0 none */
    volatile int32_t peak;               /* the loudest sample since the screen took it */
    volatile uint8_t cue;                /* heard in the cue side of a split output, before its fader */
} mx_ch_t;
/* the output split in two (the SETTINGS' OUTPUT row): 0 stereo; 1 the left side is the cue (the decks with CUE on,
 * before their faders, in mono: the headphones) and the right the master in mono (the speakers); 2 the other way
 * round. With no deck's CUE on, the cue side carries the master too */
static volatile uint8_t mx_split;
static mx_ch_t mxc[AU_VOICES] = {{4096, {4096, 4096, 4096}, 0, 0, 0, 0}, {4096, {4096, 4096, 4096}, 0, 0, 0, 0}};                         /* AU_VOICES of them (calloc at the first track: the RAM is full) */
static int16_t *au_pcm;                  /* a frame decoded (shared) */
static uint8_t au_in_yield;

static void au_fail(au_t *v, const char *why)
{
    if (v->state == AU_OPENING)
        pc_open_cancel();
    if (v->src == 1 && v->reading)
        pc_get_cancel();
    v->reading = 0;
    v->run = 0;
    v->state = AU_FAILED;
    scpy(v->why, why, sizeof v->why);
}

static void au_close(au_t *v)
{
    if (v->state == AU_OPENING)
        pc_open_cancel();
    if (v->src == 1 && v->reading)
        pc_get_cancel();
    v->reading = 0;
    v->run = 0;
    v->state = AU_OFF;
    v->why[0] = 0;
}

static uint32_t au_stream(const au_t *v, double ms)   /* a deck position (ms) as a stream sample */
{
    double s = (ms - AU_OFFSET_MS) * v->hz / 1000.0 + v->delay;
    return s <= 0 ? 0 : (uint32_t)s;
}

/* ------------------------------------------------------------------- the window --- */
/* the window from byte off on: emptied, a read started there */
static void au_win_at(au_t *v, uint32_t off)
{
    if (v->src == 1 && v->reading)
        pc_get_cancel();
    v->reading = 0;
    v->in_off = off;
    v->in_n = 0;
    v->rd = off;                         /* (never the last track's place: au_feed keeps the window from rd) */
    v->eof = off >= v->size;
}

/* the read going on, looked at; a new one started when the window runs low. 0 fine, -1 the file is lost */
static int au_feed(au_t *v)
{
    uint32_t end, keep, room;
    if (v->reading) {                    /* (the computer's only: the drive's are done at once) */
        int r = pc_get_poll();
        if (r == 0)
            return 0;
        v->reading = 0;
        if (r < 0)
            return -1;
        end = v->in_off + v->in_n;
        v->in_n += v->want < v->size - end ? v->want : v->size - end;
    }
    end = v->in_off + v->in_n;
    if (end >= v->size) {
        v->eof = 1;
        return 0;
    }
    if (v->in_n && end - v->rd >= v->in_cap * 3u / 4u && v->rd >= v->in_off)
        return 0;                        /* enough ahead (3/4 of the window: a slow read finds more waiting) */
    keep = v->rd < v->in_off ? v->in_off : v->rd > end ? end : v->rd;
    if (keep > 4096u + v->in_off)
        keep -= 4096u;                   /* (a little behind kept: a pre-roll's frames) */
    else
        keep = v->in_off;
    if (v->lp_on && v->state == AU_READY) {   /* a loop's start kept in the window, if it fits */
        uint32_t f = v->lp_s / v->spf, lo = (uint32_t)((f > 3u ? f - 3u : 0u) * v->fbytes) + v->audio_off;
        if (lo >= v->in_off && lo < keep && end - lo < v->in_cap - 4096u)
            keep = lo;
    }
    if (keep > v->in_off && keep <= end) {
        memmove(v->in, v->in + (keep - v->in_off), end - keep);
        v->in_n = end - keep;
        v->in_off = keep;
    }
    room = v->in_cap - v->in_n;
    if (room < 4096u)
        return 0;
    if (v->src == 1) {
        uint32_t n = room / 512u;
        if (n > PC_FMAX)
            n = PC_FMAX;
        if (pc_get_start(v->h, end, n, v->in + v->in_n))
            return 0;                    /* (busy with another voice's: next time) */
        v->want = n * 512u;
        v->reading = 1;
        return 0;
    } else {
        int got;
        if (room > 8192u)
            room = 8192u;
        if (room > v->size - end)
            room = v->size - end;
        else if (room > 1024u)
            room -= (end + room) % 512u; /* to a sector's end: the next refill starts on one (one SCSI read, not three) */
        v->feeding = 1;
        dg_where = WH_SOUND_RD;
        got = fat_read(&lib.fs, &v->f, end, v->in + v->in_n, room);
        dg_where = WH_DECODE;
        v->feeding = 0;
        if (got <= 0)
            return -1;
        v->in_n += (uint32_t)got;
    }
    return 0;
}

/* ------------------------------------------------------------------- the file --- */
static uint32_t au_frame_off(const au_t *v, uint32_t f)   /* frame f's byte offset (CBR: exact; VBR: near) */
{
    if (v->has_toc && v->nframes) {
        float p = (float)f * 100.0f / (float)v->nframes, a, b;
        int i = (int)p;
        if (i > 99)
            i = 99;
        a = v->toc[i];
        b = i < 99 ? v->toc[i + 1] : 256.0f;
        return v->audio_off + (uint32_t)((a + (b - a) * (p - (float)i)) * (float)v->xing_bytes / 256.0f);
    }
    return v->audio_off + (uint32_t)((float)f * v->fbytes + 0.5f);
}

static uint32_t au_frame_at(const au_t *v, uint32_t off)  /* the frame starting at off */
{
    if (off <= v->audio_off)
        return 0;
    if (v->has_toc && v->nframes && v->xing_bytes) {
        float p = (float)(off - v->audio_off) * 256.0f / (float)v->xing_bytes;
        int i;
        for (i = 0; i < 99 && v->toc[i + 1] <= p; i++)
            ;
        {
            float a = v->toc[i], b = i < 99 ? v->toc[i + 1] : 256.0f;
            float pc_ = (float)i + (b > a ? (p - a) / (b - a) : 0.0f);
            return (uint32_t)(pc_ * (float)v->nframes / 100.0f + 0.5f);
        }
    }
    return (uint32_t)((float)(off - v->audio_off) / v->fbytes + 0.5f);
}

/* the decoder sent to stream sample s (a few frames before, their sound dropped: the bit reservoir filled) */
static void au_dec_seek(au_t *v, uint32_t s)
{
    uint32_t f = s / v->spf, f0 = f > 2u ? f - 2u : 0u, off = au_frame_off(v, f0);
    mp3dec_init(v->dec);
    v->dec_s = f0 * v->spf;
    v->dec_sync = 0;
    v->skip_to = s;
    v->rd = off;
    if (off < v->in_off || off >= v->in_off + v->in_n)
        au_win_at(v, off);
}

static uint32_t au_map(const au_t *v, uint32_t at)   /* ring frame at: its stream sample */
{
    int i;
    for (i = v->nseg - 1; i > 0; i--)
        if ((int32_t)(at - v->seg[i].at) >= 0)
            break;
    return v->seg[i].s + (at - v->seg[i].at);
}

static void au_seg(au_t *v, uint32_t at, uint32_t s)   /* from ring frame at on, stream sample s on */
{
    while (v->nseg > 1 && (int32_t)(v->r - v->seg[1].at) >= 0) {   /* the segments behind the render: gone */
        memmove(&v->seg[0], &v->seg[1], (v->nseg - 1u) * sizeof v->seg[0]);
        v->nseg--;
    }
    if (v->nseg && v->seg[v->nseg - 1].at == at)
        v->nseg--;
    if (v->nseg == AU_SEGS) {
        memmove(&v->seg[0], &v->seg[1], (AU_SEGS - 1u) * sizeof v->seg[0]);
        v->nseg--;
    }
    v->seg[v->nseg].at = at;
    v->seg[v->nseg].s = s;
    v->nseg++;
}

/* a jump in the ring at frame at (a loop's end, a cut): the frames before it still ahead of the render faded out, the
 * next AU_FADE written faded in, so the sound's two sides meet at silence instead of a step (the click) */
#define AU_FADE 128u                     /* ~3 ms */
static void au_declick(au_t *v, uint32_t at)
{
    uint32_t i;
    for (i = 1; i <= AU_FADE; i++) {
        uint32_t fr = at - i;
        int32_t g = (int32_t)(i * 32768u / (AU_FADE + 1u));   /* (the last frame before the jump the quietest) */
        int16_t *p = &v->ring[2u * (fr & AU_MASK)];
        if ((int32_t)(fr - v->r) <= 1)   /* (played already, or about to be: left as it is) */
            break;
        p[0] = (int16_t)((p[0] * g) >> 15);
        p[1] = (int16_t)((p[1] * g) >> 15);
    }
    v->fade_in = AU_FADE;
}

/* the ring cut at frame at (what is past it dropped), stream sample s from there on, the decoder sent there */
static void au_cut(au_t *v, uint32_t at, uint32_t s)
{
    uint32_t f = plat_lock();
    if ((int32_t)(v->w - at) > 0)        /* the ring cut there */
        v->w = at;
    else if ((int32_t)(v->w - v->r) > 0) /* not that far yet: from where it is */
        at = v->w;
    else                                 /* the render past it (the bytes were late): from the render's place. (From w
                                          * behind it, the render's place never mapped to s and every frame cut again,
                                          * each cut dropping the read on its way: a deck starved for good) */
        at = v->w = v->r;
    if ((int32_t)(at - v->r) < (int32_t)AU_CUT)
        v->mt_reset = 1;                 /* (the grains read near the render: what they read is gone) */
    plat_unlock(f);
    au_seg(v, at, s);
    au_declick(v, at);
    au_dec_seek(v, s);
}

/* the file's start read: past an ID3v2 tag, the first frame found, a Xing / Info / LAME tag read (frames, table,
 * the encoder's delay). 1 = done; 0 = more of the file needed (the window moved); -1 not an MP3 we play */
static int au_head(au_t *v)
{
    const uint8_t *b = v->in;
    uint32_t n = v->in_n;
    mp3dec_frame_info_t info;
    if (v->in_off == 0 && n >= 10u && b[0] == 'I' && b[1] == 'D' && b[2] == '3') {
        uint32_t tag = 10u + ((uint32_t)(b[6] & 0x7F) << 21 | (uint32_t)(b[7] & 0x7F) << 14 |
                              (uint32_t)(b[8] & 0x7F) << 7 | (uint32_t)(b[9] & 0x7F)) + ((b[5] & 0x10) ? 10u : 0u);
        if (tag + 2048u > n) {           /* the tag is bigger than the window: from its end */
            if (tag >= v->size)
                return -1;
            au_win_at(v, tag);
            return 0;
        }
        b += tag, n -= tag;
        v->audio_off = tag;
    } else
        v->audio_off = v->in_off;
    memset(&info, 0, sizeof info);
    mp3dec_init(v->dec);
    if (!mp3dec_decode_frame(v->dec, b, (int)n, 0, &info) || !info.hz)
        return -1;                       /* (no frame in the window's first bytes) */
    {
        const uint8_t *h = v->dec->header;
        uint32_t fsize = (uint32_t)(hdr_frame_bytes(h, v->dec->free_format_bytes) + hdr_padding(h));
        uint32_t start = (uint32_t)info.frame_bytes - fsize, side;
        const uint8_t *fr = b + start, *x;
        v->audio_off += start;
        v->hz = (uint32_t)info.hz;
        v->spf = hdr_frame_samples(h);
        v->fbytes = (float)v->spf / 8.0f * (float)info.bitrate_kbps * 1000.0f / (float)info.hz;
        v->delay = 0;
        v->nframes = 0;
        v->has_toc = 0;
        side = HDR_TEST_MPEG1(h) ? (info.channels == 1 ? 17u : 32u) : (info.channels == 1 ? 9u : 17u);
        x = fr + 4u + side + (HDR_IS_CRC(h) ? 2u : 0u);
        if (start + fsize <= n && x + 8 <= fr + fsize &&
            (!memcmp(x, "Xing", 4) || !memcmp(x, "Info", 4))) {
            uint32_t fl = (uint32_t)x[4] << 24 | (uint32_t)x[5] << 16 | (uint32_t)x[6] << 8 | x[7];
            const uint8_t *p = x + 8;
            if (fl & 1u) {
                v->nframes = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
                p += 4;
            }
            if (fl & 2u) {
                v->xing_bytes = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
                p += 4;
            }
            if (fl & 4u) {
                memcpy(v->toc, p, 100);
                v->has_toc = !memcmp(x, "Xing", 4) && v->nframes && v->xing_bytes;
                p += 100;
            }
            if (fl & 8u)
                p += 4;
            if (p + 36 <= fr + fsize && !memcmp(p, "LAME", 4)) {   /* a LAME tag, its CRC right: rekordbox counts
                                                                    * this frame as the track's first */
                uint16_t c = 0;
                const uint8_t *z;
                int bit;
                for (z = fr; z < p + 34; z++)
                    for (c ^= *z, bit = 0; bit < 8; bit++)
                        c = (uint16_t)(c & 1u ? (c >> 1) ^ 0xA001u : c >> 1);
                if (c == (uint16_t)((uint16_t)p[34] << 8 | p[35]))
                    v->delay = -(int32_t)v->spf;
            }
            v->audio_off += fsize;       /* (the tag's frame has no sound) */
            if (v->xing_bytes > fsize)
                v->xing_bytes -= fsize;
            if (v->nframes && v->xing_bytes)
                v->fbytes = (float)v->xing_bytes / (float)v->nframes;
        }
    }
    v->audio_end = v->size;
    return 1;
}

/* ---------------------------------------------------------------- the decoding --- */
/* frames decoded into the ring while it has room and the window has the bytes; at most max. 1 = one or more */
static int au_decode(au_t *v, int max)
{
    int did = 0;
    while (max-- > 0) {
        uint32_t room = AU_RING - AU_BACK - (v->w - v->r), avail, k, ns, fstart;
        mp3dec_frame_info_t info;
        int got;
        const int16_t *p;
        if ((int32_t)(v->w - v->r) < 0)
            room = AU_RING - AU_BACK;
        else if (v->w - v->r > AU_RING - AU_BACK)
            room = 0;
        if (room < v->spf + 4u || v->rd < v->in_off)
            break;
        avail = v->in_off + v->in_n - v->rd;
        if (v->rd >= v->in_off + v->in_n || (avail < 2048u && !v->eof))
            break;                       /* (the next frames' bytes not here yet) */
        memset(&info, 0, sizeof info);
        got = mp3dec_decode_frame(v->dec, v->in + (v->rd - v->in_off), (int)avail, au_pcm, &info);
        if (!info.frame_bytes) {
            if (v->eof)                  /* the file's end: no more */
                v->rd = v->in_off + v->in_n;
            break;
        }
        if (!info.hz) {                  /* junk skipped */
            v->rd += (uint32_t)info.frame_bytes;
            continue;
        }
        {
            const uint8_t *h = v->dec->header;
            fstart = v->rd + (uint32_t)info.frame_bytes -
                     (uint32_t)(hdr_frame_bytes(h, v->dec->free_format_bytes) + hdr_padding(h));
        }
        v->rd += (uint32_t)info.frame_bytes;
        if (fstart < v->audio_off)
            continue;                    /* (the Xing frame again, after a seek to 0) */
        if (!v->dec_sync) {
            v->dec_s = au_frame_at(v, fstart) * v->spf;
            v->dec_sync = 1;
        }
        did = 1;
        ns = v->spf;
        p = au_pcm;
        for (k = 0; k < ns; k++) {
            uint32_t s = v->dec_s + k;
            int16_t l = 0, r = 0;
            if (v->lp_on && s >= v->lp_e && v->lp_e > v->lp_s) {   /* the loop's end: on from its start */
                au_seg(v, v->w, v->lp_s);
                au_declick(v, v->w);
                au_dec_seek(v, v->lp_s);
                goto next;
            }
            if (s < v->skip_to)
                continue;
            if (got) {
                if (info.channels == 2)
                    l = p[2u * k], r = p[2u * k + 1u];
                else
                    l = r = p[k];
            }
            if (v->fade_in) {            /* (just after a jump: faded in) */
                int32_t g = (int32_t)((AU_FADE - v->fade_in + 1u) * 32768u / (AU_FADE + 1u));
                l = (int16_t)((l * g) >> 15);
                r = (int16_t)((r * g) >> 15);
                v->fade_in--;
            }
            if ((int32_t)(v->w - v->r) >= 0) {   /* (behind the render: late, dropped) */
                v->ring[2u * (v->w & AU_MASK)] = l;
                v->ring[2u * (v->w & AU_MASK) + 1u] = r;
            }
            v->w++;
        }
        v->dec_s += ns;
    next:;
    }
    return did;
}

/* ------------------------------------------------------------------ a track in --- */
/* big: the bigger window may be taken (at a load, the library open and WiFi up: only if the heap keeps its spare).
 * At the start the usual window only: WiFi and the library's index still to come (the bigger one there left the
 * library no memory: "DATABASE: NO MEMORY") */
static int au_mem(au_t *v, int big)
{
    if (!au_scratch)
        au_scratch = malloc(sizeof(mp3dec_scratch_t));
    if (!au_pcm)
        au_pcm = (int16_t *)malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
    if (big && v->in && v->in_cap < AU_IN_BIG) {   /* the usual window, for a bigger one if there is room */
        free(v->in);
        v->in = 0;
    }
    if (!v->in && big) {
        void *spare;
        v->in = (uint8_t *)malloc(AU_IN_BIG);
        v->in_cap = AU_IN_BIG;
        if (v->in && !(spare = malloc(AU_HEAP_SPARE))) {
            free(v->in);
            v->in = 0;
        } else if (v->in)
            free(spare);
    }
    if (!v->in) {
        v->in = (uint8_t *)malloc(AU_IN);
        v->in_cap = AU_IN;
    }
    if (!v->dec)
        v->dec = (mp3dec_t *)malloc(sizeof(mp3dec_t));
    if (!v->ring)
        v->ring = (int16_t *)malloc(AU_RING * 4u);
    return au_scratch && au_pcm && v->in && v->dec && v->ring ? 0 : -1;
}

/* deck k's voice and its buffers, before anything else of a load takes the heap: 0 there */
static int au_reserve(int k, int big)
{
    if (!au && !(au = (au_t *)calloc(AU_VOICES, sizeof(au_t))))
        return -1;
    return au_mem(&au[k], big);
}

/* deck k's track's sound: its file opened (the drive's at once; the computer's answers later: au_step) */
static void au_load(int k, const char *path, uint32_t gen)
{
    au_t *v;
    if (!au && !(au = (au_t *)calloc(AU_VOICES, sizeof(au_t))))
        return;
    v = &au[k];
    au_close(v);
    v->gen = gen;
    if (!path[0]) {
        au_fail(v, "NO FILE");
        return;
    }
    if (au_mem(v, 1)) {                  /* the scrolling waveforms' blocks given back for it, and again */
        int i;
        for (i = 0; i < LK_DECKS; i++) {
            sc[i].id = 0;
            if (!kept_cr(sc[i].buf)) {
                free(sc[i].buf);
                sc[i].buf = 0;
            }
        }
        if (au_mem(v, 0)) {
            au_fail(v, "NO MEMORY");
            return;
        }
    }
    v->w = v->r = v->rf = 0;
    v->nseg = 0;
    v->fade_in = 0;
    v->bad_ms = 0;
    au_seg(v, 0, 0);
    v->lp_on = 0;
    v->err = 0;
    if (set.drives) {
        v->src = 0;
        if (lib.state != LIB_READY || fat_open(&lib.fs, path, &v->f)) {
            au_fail(v, "FILE NOT FOUND");
            return;
        }
        v->size = v->f.size;
        v->state = AU_PROBE;
        au_win_at(v, 0);
    } else {
        v->src = 1;
        scpy(v->path, path, sizeof v->path);
        v->ask_ms = plat_ms();
        v->state = AU_ASK;               /* (asked from au_step: the computer may be busy a moment, or the other deck
                                          * opening its own) */
    }
}

/* ------------------------------------------------------------- following the deck --- */
/* where the render should be now: the deck's playhead, AU_LAT ahead (inside its loop) */
static uint32_t au_target(const au_t *v, const deck_t *d)
{
    double rate = 1 + d->pitch / 100;
    uint32_t s = au_stream(v, deck_position(d, now_s())) + (uint32_t)(AU_LAT * (rate > 0.02 ? rate : 1.0) * v->hz / 44100.0);
    if (d->looping && d->has_loop && d->loop_end_ms > d->loop_start_ms) {
        uint32_t a = au_stream(v, d->loop_start_ms), b = au_stream(v, d->loop_end_ms);
        if (s >= b && b > a)
            s = a + (s - b) % (b - a);
    }
    return s;
}

static void au_follow(au_t *v, const deck_t *d)
{
    double rate = 1 + d->pitch / 100;
    uint32_t tgt, cur, r = v->r, lp_s = 0, lp_e = 0, near = 2u * v->hz / 1000u;
    int lp = d->looping && d->has_loop && d->loop_end_ms > d->loop_start_ms;
    int play = d->playing && !d->reverse && rate > 0.02;
    int32_t e;
    v->step = (uint32_t)(rate * v->hz / 44100.0 * 65536.0 + 0.5);
    v->sstep = (uint32_t)(v->hz / 44100.0 * 65536.0 + 0.5);
    {
        uint8_t mt = d->master_tempo && (rate > 1.0005 || rate < 0.9995);
        if (mt != v->mt) {
            v->mt_reset = 1;
            v->mt = mt;
        }
    }
    tgt = au_target(v, d);
    if (lp) {
        lp_s = au_stream(v, d->loop_start_ms);
        lp_e = au_stream(v, d->loop_end_ms);
    }
    if (lp != v->lp_on || (lp && (lp_s != v->lp_s || lp_e != v->lp_e))) {   /* a new course */
        v->lp_on = (uint8_t)lp;
        v->lp_s = lp_s;
        v->lp_e = lp_e;
        if (v->run && play) {            /* playing: from AU_CUT ahead, the sound up to there kept */
            uint32_t at = r + AU_CUT, s = au_map(v, at);
            if (lp && s >= lp_e)
                s = lp_s + (s - lp_e) % (lp_e - lp_s);
            au_cut(v, at, s);
        } else
            au_cut(v, r, tgt);
    }
    cur = au_map(v, r);
    e = (int32_t)(tgt - cur);
    if (!play) {                         /* stopped: the ring kept ready from the deck's place (a cue starts at once) */
        v->run = 0;
        if (e > (int32_t)near || e < -(int32_t)near)
            au_cut(v, r, tgt);
        return;
    }
    if (!v->run) {                       /* starting: from the deck's place, the ring kept if it has it */
        if (e > (int32_t)near || e < -(int32_t)near)
            au_cut(v, r, tgt);
        v->rf = 0;
        v->err = 0;
        v->run = 1;
        return;
    }
    if (v->reading && !v->in_n)
        return;                          /* (a seek's bytes on their way: cut again now, the read dropped, and they never
                                          * came) */
    if (e > (int32_t)(AU_JUMP_MS * v->hz / 1000u) || e < -(int32_t)(AU_JUMP_MS * v->hz / 1000u) ||
        (int32_t)(v->r - v->w) > (int32_t)(AU_JUMP_MS * v->hz / 1000u)) {
        au_cut(v, r, tgt);               /* a jump, or the bytes late (the render past the sound): the decoder at the
                                          * deck's place, the render on (the ring refills from there) */
        v->err = 0;
        return;
    }
    v->err += ((float)e - v->err) * 0.125f;   /* a little off: the speed nudged (up to 0.3 %) */
    {
        float c = v->err / (float)v->hz * 0.5f;
        if (c > 0.003f)
            c = 0.003f;
        if (c < -0.003f)
            c = -0.003f;
        v->step = (uint32_t)((float)v->step * (1.0f + c));
    }
}

/* the main loop's: each deck's voice opened, fed, decoded, kept to its deck */
static void au_step(void)
{
    int k;
    if (!au)
        return;
    for (k = 0; k < AU_VOICES; k++) {
        au_t *v = &au[k];
        const deck_t *d = k < dk.ndecks ? &dk.deck[k] : 0;
        if (v->state == AU_OFF || v->state == AU_FAILED)
            continue;
        if (!d || !d->rekordbox_id || d->gen != v->gen) {
            au_close(v);
            continue;
        }
        v->busy = 1;
        if (v->state == AU_ASK) {
            if (!pc_open_start(v->path))
                v->state = AU_OPENING;
            else if ((uint32_t)(plat_ms() - v->ask_ms) > 20000u)
                au_fail(v, "NO COMPUTER");
        }
        if (v->state == AU_OPENING) {
            uint8_t h;
            uint32_t size;
            int r = pc_open_poll(&h, &size);
            if (r < 0)
                au_fail(v, "NO AUDIO FILE");
            else if (r > 0) {
                v->h = h;
                v->size = size;
                v->state = AU_PROBE;
                au_win_at(v, 0);
            }
        }
        if (v->state == AU_PROBE || v->state == AU_HEAD || v->state == AU_READY) {
            /* a drive's read that failed (the drive stopped answering, or is being found again): asked again
             * every 300 ms, the deck kept; given up after 20 s of nothing */
            if (v->src == 1 || !v->bad_ms || (int32_t)(plat_ms() - v->bad_next) >= 0) {
                if (!au_feed(v))
                    v->bad_ms = 0;
                else if (v->src == 1)
                    au_fail(v, "READ FAILED");
                else {
                    uint32_t now = plat_ms();
                    if (!v->bad_ms)
                        v->bad_ms = now ? now : 1u;
                    v->bad_next = now + 300u;
                    if (now - v->bad_ms > 20000u)
                        au_fail(v, "READ FAILED");
                }
            }
        }
        if (v->state == AU_PROBE && !v->reading && (v->in_n >= v->in_cap / 2u || v->eof)) {
            int r = au_head(v);
            if (r < 0)
                au_fail(v, "NOT AN MP3");
            else if (r > 0) {
                v->state = AU_READY;
                v->w = v->r = v->rf = 0;
                v->nseg = 0;
                au_seg(v, 0, 0);
                au_dec_seek(v, au_stream(v, deck_position(d, now_s())));
                v->seg[0].s = v->skip_to;
            }
        }
        if (v->state == AU_READY) {
            au_follow(v, d);
            au_decode(v, 6);
        }
        v->busy = 0;
    }
}

/* while the drive is read or waited for (app.c blk_read, usbmsc.c's waits: a stick answers a read in 13 ms, and
 * now and then in a second; a load walks folders for longer): the decks' frames decoded from the bytes their windows
 * already have, into rings that hold 150 ms. Nothing read here (fat.c's sector buffer may be in use). A voice in the
 * middle of its own step is left alone, but for its own read with no loop on (a loop's end resets the window) */
static void au_idle(void)
{
    static uint8_t in;
    int k;
    if (!au || in)
        return;
    in = 1;
    for (k = 0; k < AU_VOICES; k++) {
        au_t *v = &au[k];
        if (v->state == AU_READY && v->run && (!v->busy || (v->feeding && !v->lp_on)))
            au_decode(v, 2);
    }
    in = 0;
}

/* every voice has half its window ahead, or reads nothing (the link has room for other reads) */
static int au_slack(void)
{
    int k;
    if (!au)
        return 1;
    for (k = 0; k < AU_VOICES; k++) {
        const au_t *v = &au[k];
        if (v->state != AU_PROBE && v->state != AU_HEAD && v->state != AU_READY)
            continue;
        if (v->reading || (!v->eof && (v->rd < v->in_off || v->in_off + v->in_n - v->rd < v->in_cap / 2u)))
            return 0;
    }
    return 1;
}

/* every voice has 3/4 of its window ahead, or reads nothing; *playing: one is (a track's sound coming in) */
static int au_full(int *playing)
{
    int k;
    *playing = 0;
    if (!au)
        return 1;
    for (k = 0; k < AU_VOICES; k++) {
        const au_t *v = &au[k];
        if (v->state != AU_PROBE && v->state != AU_HEAD && v->state != AU_READY)
            continue;
        if (!v->eof)
            *playing = 1;
        if (v->reading || (!v->eof && (v->rd < v->in_off || v->in_off + v->in_n - v->rd < v->in_cap * 3u / 4u)))
            return 0;
    }
    return 1;
}

/* inside plat_yield's waits (a drive's or the computer's reads): only decoding, from the bytes already here */
static void au_yield(void)
{
    int k;
    if (au_in_yield || !au)
        return;
    au_in_yield = 1;
    for (k = 0; k < AU_VOICES; k++)
        if (au[k].state == AU_READY && !au[k].busy && au[k].run)
            au_decode(&au[k], 1);
    au_in_yield = 0;
}

/* ------------------------------------------------------------------ the mixer --- */
/* a state-variable filter at f (Q12), damping 1.414 (Butterworth): its low-pass and high-pass of x, s its state */
static void mx_svf(int32_t *s, int32_t f, int32_t x, int32_t *lo, int32_t *hi)
{
    int32_t h;
    s[0] += (f * s[1]) >> 12;
    h = x - s[0] - ((5793 * s[1]) >> 12);
    s[1] += (f * h) >> 12;
    *lo = s[0];
    *hi = h;
}

/* a sample (16-bit scale) through its channel: the EQ (an isolator: three bands split at 250 Hz and 2.5 kHz by
 * Linkwitz-Riley crossovers, 24 dB / octave, two Butterworth filters in a row each way, so the bands add back flat and
 * a killed one is gone), the filter (a state-variable one, low- or high-pass, a little resonance), the fader and the
 * crossfader. 32-bit integers, 2 bits of extra precision */
static int32_t mx_side(au_t *v, const mx_ch_t *c, int side, int32_t x)
{
    int32_t y = x << 2;
    if (c->eq[0] != 4096 || c->eq[1] != 4096 || c->eq[2] != 4096) {
        int32_t *e = v->eq_s[side], l1, h1, lo, hi, mid, x2, t;
        mx_svf(e, 146, y, &l1, &h1);     /* 250 Hz */
        mx_svf(e + 2, 146, l1, &lo, &t);
        mx_svf(e + 4, 146, h1, &t, &x2);  /* x2: above 250 Hz */
        mx_svf(e + 6, 1451, x2, &l1, &h1);   /* 2.5 kHz */
        mx_svf(e + 8, 1451, l1, &mid, &t);
        mx_svf(e + 10, 1451, h1, &t, &hi);
        y = (((lo >> 1) * c->eq[0]) >> 11) + (((mid >> 1) * c->eq[1]) >> 11) +
            (((hi >> 1) * c->eq[2]) >> 11);      /* (halved first: +6 dB on a full band stays inside 32 bits) */
    }
    if (c->fmode) {
        int32_t f = c->ff, hp;
        v->sv_lo[side] += (f * v->sv_bd[side]) >> 12;
        hp = y - v->sv_lo[side] - ((3277 * v->sv_bd[side]) >> 12);
        v->sv_bd[side] += (f * hp) >> 12;
        y = c->fmode < 0 ? v->sv_lo[side] : hp;
    }
    return y >> 2;                       /* (before the fader: mx_out) */
}

#include "fx.c"                         /* the decks' effects */

/* a frame of voice k (16-bit scale) through its channel into the output */
static void mx_out(au_t *v, int k, int32_t *lr, int32_t l, int32_t r, uint32_t master_q12)
{
    mx_ch_t *c = &mxc[k];
    int32_t a, pre;
    l = mx_side(v, c, 0, l);
    r = mx_side(v, c, 1, r);
    pre = (l + r) >> 1;                  /* (the cue's: after the EQ and the filter, before the fader) */
    l = (l * c->gain) >> 12;
    r = (r * c->gain) >> 12;
    if (fxc[k].kind)
        fx_frame(k, &l, &r);
    a = l < 0 ? -l : l;
    if (r > a || -r > a)
        a = r < 0 ? -r : r;
    if (a > c->peak)
        c->peak = a;
    if (mx_split) {
        int any = mxc[0].cue | mxc[1].cue;
        int32_t m = (((l + r) >> 1) * (int32_t)master_q12) >> 5;
        int32_t q = any ? (c->cue ? (pre * (int32_t)master_q12) >> 5 : 0) : m;
        lr[mx_split == 1 ? 0 : 1] += q;
        lr[mx_split == 1 ? 1 : 0] += m;
        return;
    }
    lr[0] += (l * (int32_t)master_q12) >> 5;
    lr[1] += (r * (int32_t)master_q12) >> 5;
}

/* ---------------------------------------------------------------- master tempo --- */
/* The speed without the key (WSOLA): the render's place r still moves at the deck's speed, but the sound is grains
 * of 2 x MT_H frames read at the file's own speed, a new one every MT_H frames from near r, cross-faded. Each grain
 * starts where the sound best matches the last grain's own continuation (the search, MT_S either side), so the
 * joins do not beat. All of it in the render, in 32-bit integers. */
static int mt_ok(uint32_t p, uint32_t w)   /* ring frame p (and the next) still holds sound */
{
    return (int32_t)(w - p) >= 2 && w - p < AU_RING - 64u;
}

static int32_t mt_mono(const int16_t *ring, uint32_t p)
{
    return (ring[2u * (p & AU_MASK)] + ring[2u * (p & AU_MASK) + 1u]) >> 6;
}

static uint32_t mt_search(const au_t *v, uint32_t nominal, uint32_t natural, uint32_t w)
{
    int32_t best = -2147483647 - 1, d;
    uint32_t at = nominal, i;
    if (!mt_ok(natural, w) || !mt_ok(natural + 2u * MT_L, w))
        return nominal;
    for (d = -MT_S; d <= MT_S; d += 4) {
        uint32_t c = nominal + (uint32_t)d;
        int32_t sum = 0;
        if (!mt_ok(c, w) || !mt_ok(c + 2u * MT_L, w))
            continue;
        for (i = 0; i < 2u * MT_L; i += 2)
            sum += mt_mono(v->ring, c + i) * mt_mono(v->ring, natural + i);
        if (sum > best)
            best = sum, at = c;
    }
    return at;
}

static void mt_render(au_t *v, int k, int32_t *lr, uint32_t n, uint32_t master_q12)
{
    uint32_t i, r = v->r, rf = v->rf, step = v->step, sstep = v->sstep, w = v->w;
    const int16_t *ring = v->ring;
    if (v->mt_reset) {
        v->mt_reset = 0;
        v->g_on[0] = v->g_on[1] = 0;
        v->g_ph = 0;
    }
    for (i = 0; i < n; i++) {
        int32_t l = 0, rr = 0;
        int j;
        if (v->g_ph == 0) {              /* a new grain */
            uint8_t c = v->g_cur, nw = (uint8_t)(c ^ 1u);
            v->g_r[nw] = v->g_on[c] ? mt_search(v, r, v->g_r[c], w) : r;
            v->g_f[nw] = 0;
            v->g_on[nw] = 1;
            v->g_cur = nw;
        }
        for (j = 0; j < 2; j++) {
            uint32_t p = v->g_r[j];
            int32_t g;
            if (!v->g_on[j])
                continue;
            g = j == v->g_cur ? (int32_t)v->g_ph : MT_H - (int32_t)v->g_ph;   /* rising / falling, of MT_H */
            if (mt_ok(p, w)) {
                uint32_t a = 2u * (p & AU_MASK), b = 2u * ((p + 1u) & AU_MASK);
                int32_t f = (int32_t)(v->g_f[j] >> 1);
                int32_t a0 = ring[a], a1 = ring[a + 1], b0 = ring[b], b1 = ring[b + 1];
                l += ((a0 + (((b0 - a0) * f) >> 15)) * g) >> 9;
                rr += ((a1 + (((b1 - a1) * f) >> 15)) * g) >> 9;
            }
            v->g_f[j] += sstep;
            v->g_r[j] += v->g_f[j] >> 16;
            v->g_f[j] &= 0xFFFFu;
        }
        mx_out(v, k, lr + 2 * i, l, rr, master_q12);
        if (++v->g_ph == MT_H) {         /* the older grain done */
            v->g_ph = 0;
            v->g_on[v->g_cur ^ 1u] = 0;
        }
        rf += step;
        r += rf >> 16;
        rf &= 0xFFFFu;
    }
    v->r = r;
    v->rf = rf;
}

/* the diagnostics' (app.c, DIAG): a voice that ran dry in a render (a skip), its least decoded sound ahead */
static volatile struct {
    uint32_t skips[AU_VOICES];
    int32_t least[AU_VOICES];            /* frames */
    uint32_t why[WH_N], drops;           /* the skips by what the main loop was at; the times the sound stopped */
    uint8_t dry[AU_VOICES];
} au_dg = {{0}, {AU_RING, AU_RING}, {0}, 0, {0}};
static void au_dg_reset(void)
{
    int k;
    for (k = 0; k < AU_VOICES; k++)
        au_dg.skips[k] = 0, au_dg.least[k] = AU_RING, au_dg.dry[k] = 0;
    for (k = 0; k < WH_N; k++)
        au_dg.why[k] = 0;
    au_dg.drops = 0;
}
/* voice k: its window's bytes ahead and its size (0: no voice) */
static uint32_t au_dg_window(int k, uint32_t *cap)
{
    const au_t *v = au ? &au[k] : 0;
    *cap = v ? v->in_cap : 0;
    if (!v || v->state != AU_READY || v->rd < v->in_off || v->rd > v->in_off + v->in_n)
        return 0;
    return v->in_off + v->in_n - v->rd;
}

/* the render's: each voice playing, at its speed, added into lr (24-bit, 1 << 22 full scale at master 4096) */
static void au_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    int k;
    if (!au)
        return;
    for (k = 0; k < AU_VOICES; k++) {
        au_t *v = &au[k];
        uint32_t i, r, rf, step, w;
        const int16_t *ring = v->ring;
        if (!v->run || !ring)
            continue;
        if (v->state == AU_READY && !v->eof) {   /* (the diagnostics: enough decoded for this render?) */
            int32_t ahead = (int32_t)(v->w - v->r);
            if (ahead < (int32_t)n + 2) {
                au_dg.skips[k]++;
                au_dg.why[dg_where < WH_N ? dg_where : 0]++;
                if (!au_dg.dry[k])
                    au_dg.dry[k] = 1, au_dg.drops++;
            } else
                au_dg.dry[k] = 0;
            if (ahead < au_dg.least[k])
                au_dg.least[k] = ahead;
        }
        if (v->mt) {
            mt_render(v, k, lr, n, master_q12);
            continue;
        }
        v->mt_reset = 1;                 /* (master tempo, when it comes on, starts its grains anew) */
        r = v->r, rf = v->rf, step = v->step, w = v->w;
        for (i = 0; i < n; i++) {
            if ((int32_t)(w - r) >= 2) {
                uint32_t a = 2u * (r & AU_MASK), b = 2u * ((r + 1u) & AU_MASK);
                int32_t f = (int32_t)(rf >> 1);
                int32_t l = ring[a] + (((ring[b] - ring[a]) * f) >> 15);
                int32_t rr = ring[a + 1] + (((ring[b + 1] - ring[a + 1]) * f) >> 15);
                mx_out(v, k, lr + 2 * i, l, rr, master_q12);
            }
            rf += step;
            r += rf >> 16;
            rf &= 0xFFFFu;
        }
        v->r = r;
        v->rf = rf;
    }
}

static int au_state(int k) { return au ? au[k].state : AU_OFF; }

/* a voice's decoded sound is running short (under ~70 ms ahead of the render): the screen waits, the decoding first */
static int au_low(void)
{
    int k;
    for (k = 0; au && k < AU_VOICES; k++) {
        const au_t *v = &au[k];
        if (v->state == AU_READY && !v->eof && (int32_t)(v->w - v->r) < 3000)
            return 1;
    }
    return 0;
}

static void au_drive_gone(void)          /* the USB drive unmounted: the voices reading it stop */
{
    int k;
    for (k = 0; au && k < AU_VOICES; k++)
        if (au[k].src == 0 && au[k].state != AU_OFF && au[k].state != AU_FAILED)
            au_fail(&au[k], "DRIVE GONE");
}

static const char *au_text(int k)        /* deck k's sound, for the screen: "" playing or none */
{
    const au_t *v = au ? &au[k] : 0;
    if (!v)
        return "";
    if (v->state == AU_FAILED)
        return v->why;
    if (v->state == AU_OPENING || v->state == AU_ASK)
        return "AUDIO: ON THE COMPUTER";
    if (v->state == AU_PROBE || v->state == AU_HEAD)
        return "AUDIO: LOADING";
    return "";
}
