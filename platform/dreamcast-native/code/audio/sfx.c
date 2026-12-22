/* Sound effects and voices on the AICA through AICAflow: see include/audio/sfx.h. */
#include "audio/sfx.h"
#include <aicaflow/bank.h>
#include <aicaflow/format.h>
#include <aicaflow/host.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nm_mem.h"
#include "audio/afx_busy.h"

#define SFX_LAYERS 10u
#define SFX_RING 32u /* effect instances remembered for a stop */
#define SFX_PACK_RING 8u /* a pack's phrases remembered for its release */
#define SFX_PACK_GRACE 300u /* updates a retired pack's phrases may play on (5 s; the longest phrase is 3.8 s) */
#define SFX_HELD 4u      /* phrase requests held while a track's pack loads */
enum { SFX_SEQUENCE, SFX_NOTE, SFX_LAYER };
enum { WORD_PITCH, WORD_DIRECT, WORD_MIX, WORDS };

typedef struct { uint32_t key; uint8_t kind, track; afx_asset_t flow; } sfx_entry_t;
typedef struct {
    afx_instance_t instance;
    uint8_t want, sent_valid;
    uint8_t parked;                        /* its flow has run its NOTE and parked: patches stick from now on */
    uint8_t reported;                      /* diagnostics: an end or a refusal already on the console */
    uint16_t word[WORDS], sent[WORDS];
} sfx_layer_t;
/* Layers 0..7 have a row per rpm (or opponent level), 8 and 9 one per slip or skid value. */
#define SFX_TABLE_WORDS (8u * 128u * 3u + 2u * 16u * 3u)

static struct {
    int up;
    afx_bank_t bank;
    sfx_entry_t *entries;
    unsigned count;
    uint8_t gains[128];
    uint16_t *words;                       /* engine table, owned */
    struct { unsigned rows; const uint16_t *word[WORDS]; afx_asset_t flow; uint32_t sample; } table[SFX_LAYERS];
    sfx_layer_t layer[SFX_LAYERS];
    uint8_t controls[128];
    afx_instance_t ring[SFX_RING];
    unsigned ring_next, sample_warnings;
    unsigned engine_updates;               /* diagnostics: updates since the layers last came on (0: off) */
    /* The phrase pack of the music track resident (nm_sfx_pack): its bank, flows and the instances it started. */
    afx_bank_t pack_bank;
    sfx_entry_t *pack;
    unsigned pack_count, pack_ring_next;
    afx_instance_t pack_ring[SFX_PACK_RING];
    afx_asset_t pack_released;             /* a released pack's bank, until AICAflow has freed it */
    unsigned pack_held, pack_cut_at;       /* updates since it was released; the update its phrases were cut at */
    uint8_t pack_cut;
    int pack_loading;                      /* nm_sfx_pack_loading: requests without a flow wait for the pack */
    uint32_t held[SFX_HELD];
    unsigned held_count;
    nm_sfx_stats_t stats;
#ifdef NM_SPLASH
    unsigned reserved;                     /* nm_sfx_reserve: the flows the directory was allocated for (0: not) */
#endif
} sfx;

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void free_entries(sfx_entry_t **entries, unsigned *count) {
    for (unsigned i = 0; i < *count; ++i)
        if ((*entries)[i].flow) {
            const int result = NM_AFX_RETRY(afx_asset_free((*entries)[i].flow));
            if (result) printf("Sound effects: freeing flow %06lx failed (%d)\n", (unsigned long)(*entries)[i].key, result);
            (*entries)[i].flow = AFX_ASSET_INVALID;
        }
    free(*entries); *entries = NULL; *count = 0;
}

static void free_flows(void) {
    free_entries(&sfx.entries, &sfx.count);
    free(sfx.words); sfx.words = NULL;
#ifdef NM_SPLASH
    sfx.reserved = 0;
#endif
    if (sfx.bank.asset) (void)NM_AFX_RETRY(afx_bank_release(&sfx.bank));
    sfx.bank = (afx_bank_t){0};
}

static unsigned char *read_all(const char *path, uint32_t *size) {
    FILE *file = fopen(path, "rb");
    long bytes = -1;
    unsigned char *data = NULL;
    if (file && !fseek(file, 0, SEEK_END)) bytes = ftell(file);
    if (bytes > 36 && !fseek(file, 0, SEEK_SET) && (data = nm_alloc((size_t)bytes)) &&
        fread(data, 1, (size_t)bytes, file) != (size_t)bytes) { free(data); data = NULL; }
    if (file) fclose(file);
    *size = data ? (uint32_t)bytes : 0;
    return data;
}

/* The engine table of the .dsx: "ENG1", 10, then per layer rows, 0 and rows PITCH, MIX, DIRECT words. */
static int load_engine(const unsigned char *dsx, uint32_t size, uint32_t at) {
    if (!at) return 1; /* A bank without engine layers. */
    if (at > size || size - at < 8 || le32(dsx + at) != 0x31474e45u || le32(dsx + at + 4) != SFX_LAYERS) return 0;
    if (!(sfx.words = nm_alloc(SFX_TABLE_WORDS * sizeof(*sfx.words)))) return 0;
    const unsigned char *p = dsx + at + 8;
    uint32_t left = size - at - 8, used = 0;
    for (unsigned l = 0; l < SFX_LAYERS; ++l) {
        const unsigned rows = left >= 4 ? le16(p) : 0;
        if (rows != (l < 8 ? 128u : 16u) || left - 4 < rows * 6u) return 0;
        uint16_t *out = sfx.words + used;
        for (unsigned i = 0; i < rows * 3u; ++i) out[i] = le16(p + 4 + 2 * i);
        sfx.table[l].rows = rows;
        sfx.table[l].word[WORD_PITCH] = out;
        sfx.table[l].word[WORD_MIX] = out + rows;
        sfx.table[l].word[WORD_DIRECT] = out + 2 * rows;
        used += rows * 3u; p += 4 + rows * 6u; left -= 4 + rows * 6u;
    }
    return 1;
}

static const sfx_entry_t *find_in(const sfx_entry_t *entries, unsigned count, uint32_t key) {
    unsigned lo = 0, hi = count;
    while (lo < hi) {
        const unsigned mid = (lo + hi) / 2;
        if (entries[mid].key < key) lo = mid + 1; else hi = mid;
    }
    return lo < count && entries[lo].key == key ? &entries[lo] : NULL;
}

/* The race bank's flow for key, else the phrase pack's. */
static const sfx_entry_t *find(uint32_t key) {
    const sfx_entry_t *entry = find_in(sfx.entries, sfx.count, key);
    return entry ? entry : find_in(sfx.pack, sfx.pack_count, key);
}

/* A .dsx (tools/prepare_sfx.cpp pack) bound to bank: each directory entry's flow uploaded into *entries (*count of
 * them so far, also on a failure). The race bank's also has the velocity gains and the engine table; a phrase pack
 * has sequences only. 0: not for this bank, malformed or refused (reported). */
static int load_dsx(const afx_bank_t *bank, const unsigned char *dsx, uint32_t size, const char *name, int race,
                    sfx_entry_t **entries, unsigned *count) {
    if (size < 36 || memcmp(dsx, "DSX1", 4) || le32(dsx + 4) != 1 || le32(dsx + 24) != size ||
        le32(dsx + 28) != bank->id.low || le32(dsx + 32) != bank->id.high) {
        printf("Sound effects: %s is missing or not for its bank\n", name);
        return 0;
    }
    const uint32_t n = le32(dsx + 8), directory = le32(dsx + 12), gains = le32(dsx + 20);
#ifdef NM_SPLASH
    /* nm_sfx_reserve made the race bank's engine table and directory from this file. */
    const uint32_t reserved = race ? sfx.reserved : 0;
#else
    enum { reserved = 0 };
#endif
    if (!n || n > 4096 || directory > size || (size - directory) / 16 < n || (reserved && reserved != n) ||
        (race && (gains > size || size - gains < 128 || (!reserved && !load_engine(dsx, size, le32(dsx + 16))))) ||
        (!reserved && !(*entries = nm_calloc(n, sizeof(**entries))))) {
        printf("Sound effects: %s is malformed\n", name);
        return 0;
    }
    if (race) nm_memcpy(sfx.gains, dsx + gains, 128);
    for (uint32_t i = 0; i < n; ++i) {
        const unsigned char *e = dsx + directory + 16 * i;
        const uint32_t key = le32(e), offset = le32(e + 8), bytes = le32(e + 12);
        sfx_entry_t *entry = &(*entries)[*count];
        if ((i && key <= (*entries)[*count - 1].key) || e[4] > SFX_LAYER || offset > size || bytes > size - offset ||
            (e[4] == SFX_LAYER && (!race || e[5] >= SFX_LAYERS)) || (!race && e[4] != SFX_SEQUENCE)) {
            printf("Sound effects: %s entry %lu is malformed\n", name, (unsigned long)i);
            return 0;
        }
        *entry = (sfx_entry_t){key, e[4], e[5], AFX_ASSET_INVALID};
        ++*count;
        const int result = NM_AFX_RETRY(afx_bank_flow_upload(bank, dsx + offset, bytes, &entry->flow));
        if (result) {
            printf("Sound effects: %s flow %06lx not accepted (%d)\n", name, (unsigned long)key, result);
            entry->flow = AFX_ASSET_INVALID;
            return 0;
        }
        if (entry->kind == SFX_LAYER) {
            sfx.table[entry->track].flow = entry->flow;
            /* Its one setup's bank-relative sample address (CONTROL bits 6..0, SAMPLE_LOW): diagnostics. */
            const uint32_t image = bytes >= 20 ? le32(dsx + offset + 16) : bytes;
            if (image <= bytes - 4)
                sfx.table[entry->track].sample = (uint32_t)(le16(dsx + offset + image) & 0x7f) << 16 | le16(dsx + offset + image + 2);
        }
    }
    return 1;
}

#ifdef NM_SPLASH
/* make NATIVE_SPLASH=1 (include/boot_splash.h): what nm_sfx_init keeps in the heap, allocated before the splash and
 * the assets that load behind it, where nm_sfx_init allocates it in a build without the splash (heap.h: the blocks
 * that stay lie below the scenes'). race.dsx is read for its sizes and its engine table and freed again; nm_sfx_init
 * reads it once more for the flows. AICAflow is not called. */
int nm_sfx_reserve(const char *root) {
    char path[256];
    uint32_t size = 0;
    if (sfx.up || sfx.reserved || !root) return sfx.reserved != 0;
    nm_memset(&sfx, 0, sizeof(sfx));
    snprintf(path, sizeof(path), "%ssfx/race.dsx", root);
    unsigned char *dsx = read_all(path, &size);
    const uint32_t n = dsx && size >= 36 && !memcmp(dsx, "DSX1", 4) && le32(dsx + 4) == 1 && le32(dsx + 24) == size ? le32(dsx + 8) : 0;
    /* The engine table, then the directory: load_dsx's order. */
    if (n && n <= 4096 && load_engine(dsx, size, le32(dsx + 16)) && (sfx.entries = nm_calloc(n, sizeof(*sfx.entries)))) sfx.reserved = n;
    else { free(sfx.words); nm_memset(&sfx, 0, sizeof(sfx)); } /* nm_sfx_init says what is wrong with the file */
    free(dsx);
    return sfx.reserved != 0;
}
#endif

int nm_sfx_init(const char *root) {
    char path[256];
    uint32_t size = 0;
    unsigned char *dsx = NULL;
    if (sfx.up || !root) return sfx.up;
#ifdef NM_SPLASH
    if (!sfx.reserved)
#endif
    nm_memset(&sfx, 0, sizeof(sfx));
    snprintf(path, sizeof(path), "%ssfx/race.afb", root);
    int result = afx_bank_load_file(&sfx.bank, path);
#ifdef NM_SPLASH
    if (result && sfx.reserved) { sfx.bank = (afx_bank_t){0}; free_flows(); } /* the reserved tables go */
#endif
    if (result) { printf("Sound effects: cannot load %s (%d): none\n", path, result); sfx.bank = (afx_bank_t){0}; return 0; }
    snprintf(path, sizeof(path), "%ssfx/race.dsx", root);
    dsx = read_all(path, &size);
    if (!dsx || !load_dsx(&sfx.bank, dsx, size, path, 1, &sfx.entries, &sfx.count)) {
        puts("Sound effects: none");
        free(dsx);
        free_flows();
        return 0;
    }
    free(dsx);
    for (unsigned l = 0; l < SFX_LAYERS; ++l)
        if (sfx.words && !sfx.table[l].flow) { puts("Sound effects: an engine layer has no flow: no engine"); free(sfx.words); sfx.words = NULL; break; }
    sfx.stats.flows = sfx.count;
    sfx.up = 1;
    afx_mem_stats_t mem;
    if (!afx_mem_stats(&mem))
        printf("Sound effects: %u flows, bank %lu bytes; %lu bytes of AICA RAM free (largest %lu)\n", sfx.count,
               (unsigned long)sfx.bank.bytes, (unsigned long)mem.free_bytes, (unsigned long)mem.largest_free_block);
    return 1;
}

/* The phrases of the pack (resident or retired) that may still sound stop. */
void nm_sfx_pack_cut(void) {
    unsigned stopped = 0;
    for (unsigned i = 0; i < SFX_PACK_RING; ++i)
        if (sfx.pack_ring[i]) { (void)NM_AFX_RETRY(afx_instance_stop(sfx.pack_ring[i])); sfx.pack_ring[i] = 0; ++stopped; }
    if (stopped) ++sfx.stats.pack_cuts;
    if (sfx.pack_released && !sfx.pack_cut) { sfx.pack_cut = 1; sfx.pack_cut_at = sfx.pack_held; }
}

/* The pack's flows and bank are released: AICAflow frees each flow once its last instance has ended, and the bank
 * after its flows. A phrase still sounding plays to its end (the winner's ae2124 is sent with the finish music,
 * include/race.h); nm_sfx_pack_settling() says when the room is back, nm_sfx_pack_cut() takes it at once. */
void nm_sfx_pack_retire(void) {
    for (unsigned i = 0; i < sfx.pack_count; ++i)
        if (sfx.pack[i].flow) (void)NM_AFX_RETRY(afx_asset_release(sfx.pack[i].flow));
    free(sfx.pack); sfx.pack = NULL; sfx.pack_count = 0;
    if (sfx.pack_bank.asset) {
        if (!NM_AFX_RETRY(afx_asset_release(sfx.pack_bank.asset))) {
            sfx.pack_released = sfx.pack_bank.asset;
            sfx.pack_held = sfx.pack_cut_at = 0; sfx.pack_cut = 0;
        }
        sfx.pack_bank = (afx_bank_t){0};
    }
}

/* The pack goes at once: its phrases still sounding stop. */
void nm_sfx_pack_release(void) {
    nm_sfx_pack_cut();
    nm_sfx_pack_retire();
}

int nm_sfx_pack_settling(void) {
    if (sfx.pack_released && !afx_asset_size(sfx.pack_released)) {
        sfx.pack_released = AFX_ASSET_INVALID;
        if (sfx.pack_held > sfx.stats.pack_hold) sfx.stats.pack_hold = sfx.pack_held;
        if (sfx.pack_held - sfx.pack_cut_at > sfx.stats.pack_free) sfx.stats.pack_free = sfx.pack_held - sfx.pack_cut_at;
    }
    return sfx.pack_released != AFX_ASSET_INVALID;
}

/* Each update: a retired pack's phrases have their grace, then the room is taken back. */
static void pack_hold_update(void) {
    if (!nm_sfx_pack_settling()) return;
    if (++sfx.pack_held >= SFX_PACK_GRACE && !sfx.pack_cut) nm_sfx_pack_cut();
}

static void start(const sfx_entry_t *entry, uint8_t gain);

/* The requests held for the pack: those it has start now, the others were without a flow after all. */
static void start_held(void) {
    for (unsigned i = 0; i < sfx.held_count; ++i) {
        const sfx_entry_t *entry = find(sfx.held[i]);
        if (entry && entry->kind == SFX_SEQUENCE) { start(entry, 255); ++sfx.stats.held_starts; } else ++sfx.stats.missing;
    }
    sfx.held_count = 0;
}

void nm_sfx_pack_loading(int on) {
    if (!on && sfx.pack_loading) start_held();
    sfx.pack_loading = on;
}

int nm_sfx_pack(unsigned track, const afx_bank_t *bank, const unsigned char *dsx, uint32_t size) {
    char name[24];
    nm_sfx_pack_release();
    sfx.pack_bank = *bank;
    snprintf(name, sizeof(name), "sfx/t%02u.dsx", track);
    if (!sfx.up || !load_dsx(&sfx.pack_bank, dsx, size, name, 0, &sfx.pack, &sfx.pack_count)) {
        nm_sfx_pack_release();
        return 0;
    }
    sfx.stats.pack_flows = sfx.pack_count;
    ++sfx.stats.packs;
    start_held();
    return 1;
}

static void remember(afx_instance_t instance) {
    sfx.ring[sfx.ring_next++ % SFX_RING] = instance;
}

static void start(const sfx_entry_t *entry, uint8_t gain) {
    afx_instance_t instance;
    if (afx_instance_activate(entry->flow, &instance)) { ++sfx.stats.dropped; return; }
    if (gain != 255) (void)afx_instance_gain(instance, gain);
    ++sfx.stats.started;
    remember(instance);
    if (entry >= sfx.pack && entry < sfx.pack + sfx.pack_count) {
        sfx.pack_ring[sfx.pack_ring_next++ % SFX_PACK_RING] = instance;
        ++sfx.stats.pack_starts;
    }
}

/* update_engines (native_sound_sequencer.cpp): which layers sound, at which table row. */
static void engine_words(void) {
    if (!sfx.words) return;
    const unsigned rpm = sfx.controls[0x17] & 127, slip = sfx.controls[0x19] & 15, skid = sfx.controls[0x37] & 15;
    for (unsigned l = 0; l < SFX_LAYERS; ++l) {
        unsigned row = rpm, level_row = rpm;
        if (l == 6) level_row = sfx.controls[0x34] & 127;
        else if (l == 7) level_row = sfx.controls[0x35] & 127;
        else if (l == 8) row = level_row = slip;
        else if (l == 9) row = level_row = skid;
        sfx.layer[l].want = row != 0;
        sfx.layer[l].word[WORD_PITCH] = sfx.table[l].word[WORD_PITCH][row];
        sfx.layer[l].word[WORD_MIX] = sfx.table[l].word[WORD_MIX][level_row];
        sfx.layer[l].word[WORD_DIRECT] = sfx.table[l].word[WORD_DIRECT][level_row];
    }
}

static void stop_effects(void) {
    for (unsigned i = 0; i < SFX_RING; ++i)
        if (sfx.ring[i]) { (void)afx_instance_stop(sfx.ring[i]); sfx.ring[i] = 0; }
}

/* The board's samples per layer, sent once at boot (be16..be36): the flows hold these. */
static const uint8_t layer_samples[][2] = {
    {0x16, 2}, {0x18, 4}, {0x1b, 6}, {0x1c, 3}, {0x1d, 1}, {0x1e, 2}, {0x1f, 5}, {0x36, 9},
};

void nm_sfx_command(uint32_t command) {
    if (!sfx.up) return;
    const uint8_t status = (uint8_t)(command >> 16), a = (uint8_t)(command >> 8), b = (uint8_t)command;
    if ((status & 0xf0) == 0xa0 && a >= 0x20 && a <= 0x22) {
        const sfx_entry_t *entry = find(command);
        if (entry && entry->kind == SFX_SEQUENCE) start(entry, 255);
        else if (!entry && sfx.pack_loading && sfx.held_count < SFX_HELD) sfx.held[sfx.held_count++] = command;
        else ++sfx.stats.missing;
    } else if ((status & 0xf0) == 0x90 && b) {
        const sfx_entry_t *entry = find(command & UINT32_C(0xffff00));
        if (entry && entry->kind == SFX_NOTE) start(entry, sfx.gains[b & 127]); else ++sfx.stats.missing;
    } else if (status == 0xbe && a == 0x50) {
        if (b == 0x7e) return; /* The music only. */
        stop_effects();
        if (b != 0x7d) /* The engine layers too, until the next engine controller. */
            for (unsigned l = 0; l < SFX_LAYERS; ++l) sfx.layer[l].want = 0;
    } else if (status == 0xbe && ((a >= 0x16 && a <= 0x1f && a != 0x1a) || (a >= 0x34 && a <= 0x37))) {
        sfx.controls[a] = b & 127;
        for (unsigned i = 0; i < sizeof(layer_samples) / sizeof(layer_samples[0]); ++i)
            if (layer_samples[i][0] == a && layer_samples[i][1] != (b & 127) && sfx.sample_warnings++ < 4)
                printf("Sound effects: engine sample be%02x%02x is not the boot one (%02x): kept\n", a, b, layer_samples[i][1]);
        engine_words();
    }
}

/* Diagnostics of the engine layers on the console (a few lines a race): each layer's flow ending or a command
 * of it the ARM7 refused, once a layer; and, two seconds after the layers come on and when they go off, their
 * states with the AICA's own view of their voices (key on, level, direct send, pitch, envelope). */
#ifdef _arch_dreamcast
#include <dc/g2bus.h>
#define SFX_AICA_REG 0xa0700000u
/* The first channel playing the layer's sample that no earlier layer of this report took (layers 0/5, 3/4 and
 * 6/7 share a sample, each on its own voice). */
static int engine_voice(unsigned l, uint64_t *taken, char *out, size_t size) {
    if (!sfx.bank.asset) return 0;
    const uint32_t want = afx_asset_addr(sfx.bank.asset) + sfx.table[l].sample;
    for (unsigned c = 0; c < 64; ++c) {
        const uint32_t at = SFX_AICA_REG + c * 0x80u, control = g2_read_32(at) & 0xffffu;
        if ((*taken >> c & 1u) || ((control & 0x7fu) << 16 | (g2_read_32(at + 4) & 0xffffu)) != want) continue;
        *taken |= UINT64_C(1) << c;
        g2_write_32(SFX_AICA_REG + 0x280cu, c << 8); /* MSLC: the envelope monitor on this channel */
        (void)g2_read_32(SFX_AICA_REG + 0x2810u);   /* the monitor follows a sample later: read twice */
        const uint32_t eg = g2_read_32(SFX_AICA_REG + 0x2810u) & 0xffffu;
        return snprintf(out, size, " c%u%s t%02lx d%lx p%04lx e%lu/%04lx", c, control & 0x4000u ? "" : " off",
                        (unsigned long)(g2_read_32(at + 0x28) >> 8 & 0xffu), (unsigned long)(g2_read_32(at + 0x24) >> 8 & 15u),
                        (unsigned long)(g2_read_32(at + 0x18) & 0xffffu), (unsigned long)(eg >> 13 & 3u), (unsigned long)(eg & 0x1fffu));
    }
    return snprintf(out, size, " no voice");
}
#else
static int engine_voice(unsigned l, uint64_t *taken, char *out, size_t size) { (void)l; (void)taken; (void)out; (void)size; return 0; }
#endif

static void engine_report(const char *when) {
    char line[1024];
    uint64_t taken = 0;
    int n = snprintf(line, sizeof(line), "Sound effects: engine %s (rpm %u slip %u skid %u; starts %u patches %u put off %u):",
                     when, sfx.controls[0x17], sfx.controls[0x19], sfx.controls[0x37], sfx.stats.layer_starts,
                     sfx.stats.patches, sfx.stats.retries);
    for (unsigned l = 0; l < SFX_LAYERS && n > 0 && (size_t)n < sizeof(line); ++l) {
        const sfx_layer_t *layer = &sfx.layer[l];
        afx_instance_status_t status;
        if (!layer->instance || afx_instance_status(layer->instance, &status)) {
            n += snprintf(line + n, sizeof(line) - (size_t)n, " | L%u -", l);
            continue;
        }
        n += snprintf(line + n, sizeof(line) - (size_t)n, " | L%u s%lu r%lu %04x/%04x/%04x", l, (unsigned long)status.state,
                      (unsigned long)status.result, layer->sent[WORD_PITCH], layer->sent[WORD_MIX], layer->sent[WORD_DIRECT]);
        if ((size_t)n < sizeof(line)) n += engine_voice(l, &taken, line + n, sizeof(line) - (size_t)n);
    }
    puts(line);
}

static void engine_watch(unsigned l) {
    sfx_layer_t *layer = &sfx.layer[l];
    afx_instance_status_t status;
    if (layer->reported || !layer->instance || afx_instance_status(layer->instance, &status)) return;
    if (status.state == AFX_DONE || status.state == AFX_ERROR || status.result) {
        layer->reported = 1;
        printf("Sound effects: engine layer %u: state %lu result %lu detail %lu (position %lu)\n", l, (unsigned long)status.state,
               (unsigned long)status.result, (unsigned long)status.detail, (unsigned long)status.position);
    }
}

void nm_sfx_update(void) {
    if (!sfx.up || !sfx.words) return;
    pack_hold_update();
    static const uint32_t field[WORDS] = {AFX_FIELD_PITCH, AFX_FIELD_DIRECT, AFX_FIELD_MIX}; /* ascending */
    unsigned wanted = 0;
    for (unsigned l = 0; l < SFX_LAYERS; ++l) wanted += sfx.layer[l].want;
    if (!wanted && sfx.engine_updates) { engine_report("off"); sfx.engine_updates = 0; }
    /* Once keyed on, a layer stays keyed until shutdown: off is its level and direct send at zero (TL 255, DISDL 0),
     * on again its words; as the scripted races, which never stop the engine, and no new key-on for each race. */
    for (unsigned l = 0; l < SFX_LAYERS; ++l) {
        sfx_layer_t *layer = &sfx.layer[l];
        if (!layer->want && !layer->instance) continue;
        if (!layer->instance) {
            if (afx_instance_activate(sfx.table[l].flow, &layer->instance)) { layer->instance = 0; ++sfx.stats.dropped; continue; }
            layer->sent_valid = layer->parked = 0;
            ++sfx.stats.layer_starts;
        }
        engine_watch(l);
        /* The ARM7 takes queued commands before it runs a new flow's events, so a patch right after the
         * activation lands before the flow's NOTE, which then installs its setup over it (DIRECT 0). Words go
         * once the flow has parked, all of them the first time. */
        if (!layer->parked) {
            afx_instance_status_t status;
            const int result = afx_instance_status(layer->instance, &status);
            if (result == -AFX_STALE_GENERATION) { layer->instance = 0; continue; }
            if (result || status.state != AFX_PARKED) continue;
            layer->parked = 1; layer->sent_valid = 0;
        }
        uint16_t word[WORDS];
        nm_memcpy(word, layer->word, sizeof(word));
        if (!layer->want) {
            word[WORD_PITCH] = layer->sent_valid ? layer->sent[WORD_PITCH] : word[WORD_PITCH];
            word[WORD_DIRECT] = 0;
            word[WORD_MIX] = (uint16_t)(0xff00u | (word[WORD_MIX] & 0xffu));
        }
        uint32_t mask = 0;
        uint16_t values[WORDS];
        unsigned n = 0;
        for (unsigned w = 0; w < WORDS; ++w)
            if (!layer->sent_valid || word[w] != layer->sent[w]) { mask |= 1u << field[w]; values[n++] = word[w]; }
        if (!mask) continue;
        const int result = afx_instance_patch(layer->instance, 0, mask, values);
        if (!result) {
            nm_memcpy(layer->sent, word, sizeof(layer->sent)); layer->sent_valid = 1; ++sfx.stats.patches;
        } else if (result == -AFX_STALE_GENERATION) layer->instance = 0; /* Ended: started again while wanted. */
        else ++sfx.stats.retries;
    }
    if (wanted && sfx.engine_updates++ == 120) engine_report("on");
}

void nm_sfx_shutdown(void (*wait_ms)(unsigned)) {
    if (!sfx.up) return;
    nm_sfx_pack_release();
    for (unsigned l = 0; l < SFX_LAYERS; ++l) sfx.layer[l].want = 0;
    stop_effects();
    /* Every instance that may still run: the engine layers (stopped below) and the ring's. */
    afx_instance_t pending[SFX_LAYERS];
    for (unsigned l = 0; l < SFX_LAYERS; ++l) pending[l] = sfx.layer[l].instance;
    for (unsigned i = 0; i < 1000; ++i) {
        unsigned live = 0;
        afx_instance_status_t status;
        for (unsigned l = 0; l < SFX_LAYERS; ++l) {
            if (sfx.layer[l].instance) {
                const int result = afx_instance_stop(sfx.layer[l].instance);
                if (!result || result == -AFX_STALE_GENERATION) sfx.layer[l].instance = 0;
            }
            if (pending[l] && afx_instance_status(pending[l], &status) == -AFX_STALE_GENERATION) pending[l] = 0;
            live += pending[l] != 0 || sfx.layer[l].instance != 0;
        }
        /* One-shots end by themselves; a stopped one goes stale. Flows still referenced refuse to be freed. */
        int busy = 0;
        for (unsigned k = 0; k < sfx.count && !live; ++k)
            if (sfx.entries[k].flow) {
                if (afx_asset_free(sfx.entries[k].flow)) busy = 1; else sfx.entries[k].flow = AFX_ASSET_INVALID;
            }
        if (!live && !busy && !nm_sfx_pack_settling()) break;
        if (wait_ms) wait_ms(1);
    }
    free_flows();
    printf("Sound effects: shut down (started %u, without a flow %u, refused %u, engine layer starts %u, engine patches %u, put off %u)\n",
           sfx.stats.started, sfx.stats.missing, sfx.stats.dropped, sfx.stats.layer_starts, sfx.stats.patches, sfx.stats.retries);
    printf("Sound effects: phrase packs %u, phrases started from them %u (%u held for their pack); phrases cut %u times, "
           "a retired pack held its RAM %u updates at most, %u after its phrases had ended or were cut\n", sfx.stats.packs,
           sfx.stats.pack_starts, sfx.stats.held_starts, sfx.stats.pack_cuts, sfx.stats.pack_hold, sfx.stats.pack_free);
    sfx.up = 0;
}

const nm_sfx_stats_t *nm_sfx_stats(void) { return &sfx.stats; }
