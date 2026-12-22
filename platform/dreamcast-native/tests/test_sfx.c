/* Host check of code/audio/sfx.c against a fake AICAflow (ABI 8, many instances): a missing
 * bank, loading a synthetic bank (sequences, a note, ten engine layers), the engine layers
 * keyed on and patched with only the words that changed, two commands in one update giving
 * one patch, a patch put off by a full queue, slip and skid layers, velocity gains, effect and
 * engine stops, commands without a flow, a track's phrase pack (taken, its phrases started, requests held
 * while it loads, a wrong one refused, released with a phrase still sounding), and shutdown freeing
 * everything. Built by the Makefile's check target with ASan/UBSan.
 *
 *   test_sfx [ASSET_ROOT [NATIVE.sound]]
 * With ASSET_ROOT: also loads ASSET_ROOT/sfx/race.afb/.dsx (recipes/build_sfx.sh). With a
 * command file of tests/trace_race_native.c --sound: replays it a frame at a time (one update
 * per frame, as the updater) and prints what reaches AICAflow per frame. */
#include "../code/audio/sfx.c"

#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>

#define FAKE_INSTANCES 64u
#define FAKE_FLOWS 512u
static struct {
    uint32_t bank_low, bank_high; int banks_live;
    struct { int live; int controlled; int released; afx_asset_t bank; } flow[FAKE_FLOWS + 1];
    unsigned flows_live, next_flow;
    struct { int live, stopping, controlled, running; unsigned age; afx_asset_t flow; uint32_t mask; uint16_t values[AFX_FIELD_COUNT]; } inst[FAKE_INSTANCES];
    uint16_t generation;
    unsigned activations, patches, gains, stops, engine_stops, full_once, refuse, park_late;
    uint8_t last_gain; int controlled_upload;
    afx_asset_t released_bank; /* a pack's bank released while its flows live: freed after them */
} fake;
static uint32_t controlled_keys_seen;
/* One-shots end after this many frames (replays: the announcer's phrases last 1 to 2 s). */
static unsigned fake_age = 30;

/* busy_every N: every Nth call of the uploads and frees answers -AFX_BUSY and does nothing, as AICAflow does while its
 * driver lock is held (audio/afx_busy.h). */
static unsigned busy_every, busy_tick, busy_answers;
static int busy_now(void) {
    if (!busy_every || ++busy_tick % busy_every) return 0;
    ++busy_answers; return 1;
}
int afx_mem_stats(afx_mem_stats_t *s) { memset(s, 0, sizeof(*s)); s->free_bytes = 1000000; s->largest_free_block = 900000; return 0; }
int afx_bank_load_file(afx_bank_t *bank, const char *path) {
    FILE *f = fopen(path, "rb");
    unsigned char h[32];
    if (!f) return -AFX_BAD_BOUNDS;
    const size_t n = fread(h, 1, 32, f); fclose(f);
    if (n != 32 || le32(h) != AFX_BANK_MAGIC) return -AFX_BAD_FORMAT;
    bank->asset = 1; bank->id.low = le32(h + 8); bank->id.high = le32(h + 12); bank->bytes = le32(h + 20);
    ++fake.banks_live; return 0;
}
int afx_bank_release(afx_bank_t *bank) { if (busy_now()) return -AFX_BUSY; if (bank->asset) --fake.banks_live; *bank = (afx_bank_t){0}; return 0; }
/* The chunked sample-bank upload (host.h): one DMA in flight, complete on its second poll. */
static struct { afx_asset_t asset; uint32_t size, cursor, pending; int polls, finished, in_flight; unsigned dmas, begins; } stream;
int afx_sample_bank_stream_begin(uint32_t bytes, afx_asset_t *out) {
    if (busy_now()) return -AFX_BUSY;
    if (!bytes) return -AFX_BAD_BOUNDS;
    stream = (__typeof__(stream)){2000 + stream.begins + 1, bytes, 0, 0, 0, 0, 0, stream.dmas, stream.begins + 1};
    ++fake.banks_live; *out = stream.asset; return 0;
}
int afx_sample_bank_stream_dma_begin(afx_asset_t bank, uint32_t offset, const void *data, uint32_t bytes) {
    if (busy_now() || bank != stream.asset || stream.in_flight) return -AFX_BUSY;
    if (((uintptr_t)data & 31u) || offset != stream.cursor || bytes > stream.size - offset ||
        ((bytes & 31u) && offset + bytes != stream.size)) return -AFX_BAD_BOUNDS;
    stream.in_flight = 1; stream.pending = bytes; stream.polls = 0; ++stream.dmas; return 0;
}
int afx_sample_bank_stream_dma_poll(afx_asset_t bank, bool *complete) {
    *complete = false;
    if (busy_now()) return -AFX_BUSY;
    if (bank != stream.asset || !stream.in_flight) return -AFX_BAD_BOUNDS;
    if (++stream.polls < 2) return 0;
    stream.in_flight = 0; stream.cursor += stream.pending; *complete = true; return 0;
}
int afx_sample_bank_stream_finish(afx_asset_t bank) {
    if (busy_now()) return -AFX_BUSY;
    if (bank != stream.asset || stream.in_flight || stream.cursor != stream.size) return -AFX_BAD_BOUNDS;
    stream.finished = 1; return 0;
}
int afx_bank_flow_upload(const afx_bank_t *bank, const void *data, uint32_t size, afx_asset_t *out) {
    if (busy_now()) return -AFX_BUSY;
    if (!bank->asset || !data || size < 16 || fake.next_flow >= FAKE_FLOWS) return -AFX_BAD_FORMAT;
    const afx_asset_t flow = ++fake.next_flow + 100;
    fake.flow[fake.next_flow].live = 1; fake.flow[fake.next_flow].released = 0; fake.flow[fake.next_flow].bank = bank->asset;
    /* Synthetic flows say "CTRL" when controlled; a real AFX has its flags at 12. */
    fake.flow[fake.next_flow].controlled = !memcmp(data, "CTRL", 4) || (!memcmp(data, "AFX2", 4) && (le32((const uint8_t *)data + 12) & 1));
    ++fake.flows_live; *out = flow; return 0;
}
static int flow_index(afx_asset_t flow) { return flow > 100 && flow - 100 <= fake.next_flow ? (int)(flow - 100) : -1; }
/* A released bank goes once no live flow holds it (AICAflow: the flow retains its bank until it is freed). */
static void free_released_bank(void) {
    if (!fake.released_bank) return;
    for (unsigned i = 1; i <= fake.next_flow; ++i) if (fake.flow[i].live && fake.flow[i].bank == fake.released_bank) return;
    fake.released_bank = 0; --fake.banks_live;
}
/* AICAflow's afx_asset_release: freed now, or once the last instance of a flow (the last flow of a bank) has gone. */
int afx_asset_release(afx_asset_t asset) {
    if (busy_now()) return -AFX_BUSY;
    const int i = flow_index(asset);
    if (i < 0) { /* a bank */
        if (!asset || fake.released_bank) return -AFX_INVALID_HANDLE;
        fake.released_bank = asset; free_released_bank(); return 0;
    }
    if (!fake.flow[i].live) return -AFX_INVALID_HANDLE;
    for (unsigned k = 0; k < FAKE_INSTANCES; ++k) if (fake.inst[k].live && fake.inst[k].flow == asset) { fake.flow[i].released = 1; return 0; }
    fake.flow[i].live = 0; --fake.flows_live; free_released_bank(); return 0;
}
uint32_t afx_asset_size(afx_asset_t asset) { return asset && asset == fake.released_bank ? 4096u : 0u; }
int afx_asset_free(afx_asset_t asset) {
    if (busy_now()) return -AFX_BUSY;
    if (asset > 2000 && asset == stream.asset) { stream.asset = 0; --fake.banks_live; return 0; } /* unfinished stream */
    const int i = flow_index(asset);
    if (i < 0 || !fake.flow[i].live) return -AFX_INVALID_HANDLE;
    for (unsigned k = 0; k < FAKE_INSTANCES; ++k) if (fake.inst[k].live && fake.inst[k].flow == asset) return -AFX_BUSY;
    fake.flow[i].live = 0; --fake.flows_live; return 0;
}
static int resolve(afx_instance_t i) {
    const unsigned k = (i & 0xffffu) - 1u;
    return k < FAKE_INSTANCES && fake.inst[k].live && (i >> 16) == fake.generation ? (int)k : -1;
}
int afx_instance_activate(afx_asset_t flow, afx_instance_t *out) {
    const int f = flow_index(flow);
    if (f < 0 || !fake.flow[f].live) return -AFX_INVALID_HANDLE;
    if (fake.refuse) { --fake.refuse; return -AFX_NO_CHANNELS; }
    for (unsigned k = 0; k < FAKE_INSTANCES; ++k)
        if (!fake.inst[k].live) {
            fake.inst[k] = (__typeof__(fake.inst[k])){1, 0, fake.flow[f].controlled, (int)fake.park_late, 0, flow, 0, {0}};
            ++fake.activations; *out = ((uint32_t)fake.generation << 16) | (k + 1u); return 0;
        }
    return -AFX_NO_FLOW_SLOTS;
}
int afx_instance_gain(afx_instance_t i, uint8_t gain) { if (resolve(i) < 0) return -AFX_STALE_GENERATION; ++fake.gains; fake.last_gain = gain; return 0; }
int afx_instance_stop(afx_instance_t i) {
    const int k = resolve(i);
    if (k < 0) return -AFX_STALE_GENERATION;
    ++fake.stops; fake.engine_stops += fake.inst[k].controlled; fake.inst[k].stopping = 1; return 0;
}
int afx_instance_patch(afx_instance_t i, uint8_t channel, uint32_t mask, const uint16_t *values) {
    const int k = resolve(i);
    if (k < 0) return -AFX_STALE_GENERATION;
    if (channel || !mask || (mask & ~AFX_PATCH_FIELD_MASK) || !fake.inst[k].controlled) return -AFX_BAD_COMMAND;
    if (fake.full_once) { fake.full_once = 0; return -AFX_IPC_FULL; }
    unsigned n = 0;
    for (unsigned f = 0; f < AFX_FIELD_COUNT; ++f) if (mask & (1u << f)) fake.inst[k].values[f] = values[n++];
    fake.inst[k].mask |= mask; ++fake.patches; return 0;
}
int afx_instance_status(afx_instance_t i, afx_instance_status_t *out) {
    const int k = resolve(i);
    if (k < 0) return -AFX_STALE_GENERATION;
    memset(out, 0, sizeof(*out)); out->state = fake.inst[k].controlled && !fake.inst[k].running ? AFX_PARKED : AFX_RUNNING; return 0;
}
/* AICAflow's event thread between updates: stopped instances and one-shots older than 30 frames end. */
static void frame(void) {
    for (unsigned k = 0; k < FAKE_INSTANCES; ++k) fake.inst[k].running = 0; /* a new flow has run to its PARK */
    for (unsigned k = 0; k < FAKE_INSTANCES; ++k)
        if (fake.inst[k].live && (fake.inst[k].stopping || (!fake.inst[k].controlled && ++fake.inst[k].age > fake_age))) {
            fake.inst[k].live = 0;
            const int i = flow_index(fake.inst[k].flow);
            if (i >= 0 && fake.flow[i].released) {
                unsigned still = 0;
                for (unsigned j = 0; j < FAKE_INSTANCES; ++j) still += fake.inst[j].live && fake.inst[j].flow == fake.inst[k].flow;
                if (!still) { fake.flow[i].live = fake.flow[i].released = 0; --fake.flows_live; free_released_bank(); }
            }
        }
}
static void wait_ms(unsigned ms) { (void)ms; frame(); }
static unsigned live(int controlled) {
    unsigned n = 0;
    for (unsigned k = 0; k < FAKE_INSTANCES; ++k) n += fake.inst[k].live && fake.inst[k].controlled == controlled;
    return n;
}
/* Engine layers keyed and not patched silent (DIRECT 0, TL 255). */
static unsigned audible(void) {
    unsigned n = 0;
    for (unsigned k = 0; k < FAKE_INSTANCES; ++k)
        n += fake.inst[k].live && fake.inst[k].controlled && fake.inst[k].values[AFX_FIELD_DIRECT] &&
             (fake.inst[k].values[AFX_FIELD_MIX] >> 8) != 0xff;
    return n;
}
static const uint16_t *layer_values(unsigned l) {
    const int k = resolve(sfx.layer[l].instance);
    return k < 0 ? NULL : fake.inst[k].values;
}


static int failures;
static void expect(int ok, const char *what, ...) {
    if (ok) return;
    va_list args; va_start(args, what);
    fputs("FAIL: ", stdout); vprintf(what, args); fputc('\n', stdout);
    va_end(args); ++failures;
}

static void put32(unsigned char *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (unsigned char)(v >> (8 * i)); }
static void put16(unsigned char *p, uint16_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
/* A phrase pack's .dsx (prepare_sfx pack without gains or engine table): sequences of 16-byte flows, bound to the bank
 * id low/high. Returns its size. */
static uint32_t pack_dsx(unsigned char *d, const uint32_t *keys, unsigned count, uint32_t low, uint32_t high) {
    memset(d, 0, 36 + 32 * count);
    memcpy(d, "DSX1", 4); put32(d + 4, 1); put32(d + 8, count); put32(d + 12, 36); put32(d + 28, low); put32(d + 32, high);
    uint32_t flows = 36 + 16 * count;
    for (unsigned i = 0; i < count; ++i) {
        unsigned char *e = d + 36 + 16 * i;
        put32(e, keys[i]); e[5] = 4; put32(e + 8, flows); put32(e + 12, 16);
        memcpy(d + flows, "FLOW", 4); flows += 16;
    }
    put32(d + 24, flows);
    return flows;
}
/* A bank and a .dsx in prepare_sfx's layout: flows of 16 bytes, "CTRL" for the engine layers.
 * Table: PITCH 0x1000+layer*0x100+row, MIX 0x2000+row, DIRECT 0x3000+layer (by row for layer 8). */
static void write_assets(const char *root) {
    char path[256];
    snprintf(path, sizeof(path), "%s/sfx", root); mkdir(path, 0700);
    unsigned char afb[64] = {0};
    put32(afb, AFX_BANK_MAGIC); put32(afb + 8, 0x1111); put32(afb + 12, 0x2222); put32(afb + 20, 32);
    snprintf(path, sizeof(path), "%s/sfx/race.afb", root);
    FILE *f = fopen(path, "wb"); fwrite(afb, 1, sizeof(afb), f); fclose(f);
    static unsigned char d[16384];
    memset(d, 0, sizeof(d));
    uint32_t at = 36;
    memcpy(d, "DSX1", 4); put32(d + 4, 1); put32(d + 28, 0x1111); put32(d + 32, 0x2222);
    put32(d + 20, at); for (unsigned v = 0; v < 128; ++v) d[at + v] = (unsigned char)(v == 127 ? 255 : v * 2); at += 128;
    put32(d + 16, at); memcpy(d + at, "ENG1", 4); put32(d + at + 4, 10); at += 8;
    for (unsigned l = 0; l < 10; ++l) {
        const unsigned rows = l < 8 ? 128 : 16;
        put16(d + at, (uint16_t)rows); at += 4;
        for (unsigned r = 0; r < rows; ++r) put16(d + at + 2 * r, (uint16_t)(0x1000 + l * 0x100 + r));
        for (unsigned r = 0; r < rows; ++r) put16(d + at + 2 * (rows + r), (uint16_t)(0x2000 + r));
        for (unsigned r = 0; r < rows; ++r) put16(d + at + 2 * (2 * rows + r), (uint16_t)(0x3000 + l + (l == 8 ? r : 0)));
        at += rows * 6;
    }
    const uint32_t keys[] = {0x9e0700, 0xae2109, 0xae210c, 0xbe0000, 0xbe0001, 0xbe0002, 0xbe0003, 0xbe0004,
                             0xbe0005, 0xbe0006, 0xbe0007, 0xbe0008, 0xbe0009};
    const unsigned count = sizeof(keys) / sizeof(keys[0]);
    put32(d + 8, count); put32(d + 12, at);
    uint32_t flows = at + 16 * count;
    for (unsigned i = 0; i < count; ++i) {
        unsigned char *e = d + at + 16 * i;
        const unsigned kind = keys[i] >= 0xbe0000 ? 2 : keys[i] >= 0xae0000 ? 0 : 1;
        put32(e, keys[i]); e[4] = (unsigned char)kind; e[5] = (unsigned char)(kind == 2 ? keys[i] & 15 : kind == 0 ? 4 : 0);
        put32(e + 8, flows); put32(e + 12, 16);
        memcpy(d + flows, kind == 2 ? "CTRL" : "FLOW", 4); flows += 16;
    }
    put32(d + 24, flows);
    snprintf(path, sizeof(path), "%s/sfx/race.dsx", root);
    f = fopen(path, "wb"); fwrite(d, 1, flows, f); fclose(f);
}

/* tests/trace_race_native.c --sound: commands by reference frame, one update per frame. */
static void replay(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { printf("cannot read %s\n", path); ++failures; return; }
    long frame_now = -1, first = -1, last = 0, previous = -1;
    unsigned commands = 0, frames_with_patches = 0, worst = 0, worst_frame = 0, worst_starts = 0;
    unsigned long total = 0;
    unsigned histogram[12] = {0};
    char line[128];
    nm_sfx_stats_t before = sfx.stats;
    unsigned fake_before = fake.patches;
    for (;;) {
        long at = -1; unsigned long cmd = 0;
        const int got = fgets(line, sizeof(line), f) && sscanf(line, "frame=%ld tick=%*ld cmd=%lx", &at, &cmd) == 2;
        if (!got || at != frame_now) {
            if (frame_now >= 0) {
                /* Every frame from the previous command's to this one: the updater runs each frame. */
                for (long g = previous < 0 ? frame_now : previous + 1; g <= frame_now; ++g) {
                    const unsigned p0 = fake.patches, a0 = fake.activations, s0 = fake.stops;
                    nm_sfx_update(); frame();
                    const unsigned work = fake.patches - p0 + fake.activations - a0 + fake.stops - s0;
                    total += work; ++histogram[work < 11 ? work : 11];
                    frames_with_patches += work != 0;
                    if (work > worst) { worst = work; worst_frame = (unsigned)g; worst_starts = fake.activations - a0; }
                }
                previous = frame_now; last = frame_now;
            }
            if (!got) break;
            frame_now = at; if (first < 0) first = at;
        }
        nm_sfx_command((uint32_t)cmd); ++commands;
    }
    fclose(f);
    printf("replay %s: %u commands over frames %ld..%ld; AICAflow commands from effects and engine: %lu "
           "(patches %u, one-shots started %u, without a flow %u, refused %u), %u frames with any, at most %u in a frame "
           "(frame %u, %u starts); frames by command count 0..10, 11+:",
           path, commands, first, last, total, fake.patches - fake_before, sfx.stats.started - before.started,
           sfx.stats.missing - before.missing, sfx.stats.dropped - before.dropped, frames_with_patches, worst, worst_frame, worst_starts);
    for (unsigned i = 0; i < 12; ++i) printf(" %u", histogram[i]);
    putchar('\n');
}

int main(int argc, char **argv) {
    char root[64] = "/tmp/nm-sfx-XXXXXX", slash[80];
    if (!mkdtemp(root)) return perror("mkdtemp"), 1;
    snprintf(slash, sizeof(slash), "%s/", root);
    fake.generation = 1;

    expect(!nm_sfx_init(slash) && !sfx.up && !fake.banks_live, "no bank: no effects");
    nm_sfx_command(0xae2109); nm_sfx_update(); expect(!fake.activations, "without effects nothing starts");

#ifdef NM_SPLASH
    /* make NATIVE_SPLASH=1 (include/boot_splash.h): the kept tables before the splash, filled by nm_sfx_init. */
    expect(!nm_sfx_reserve(slash) && !sfx.entries && !sfx.words, "splash: nothing reserved without a .dsx");
#endif
    write_assets(root);
#ifdef NM_SPLASH
    expect(nm_sfx_reserve(slash) && sfx.reserved == 13 && sfx.entries && sfx.words && !sfx.count && !sfx.up &&
           !fake.flows_live && !fake.banks_live, "splash: the directory and the engine table reserved, AICAflow not asked");
    const sfx_entry_t *const reserved_entries = sfx.entries;
    const uint16_t *const reserved_words = sfx.words;
    expect(nm_sfx_reserve(slash) && sfx.entries == reserved_entries, "splash: reserved once");
#endif
    expect(nm_sfx_init(slash) && sfx.count == 13 && fake.flows_live == 13 && sfx.words, "the synthetic bank loads (%u)", sfx.count);
#ifdef NM_SPLASH
    expect(sfx.entries == reserved_entries && sfx.words == reserved_words, "splash: the flows went into the reserved tables");
#endif

    /* Engine on: rpm 1 keys layers 0..7 on; once their flows have parked (a patch before would land before the
     * flow's NOTE, which overwrites it), every word sent once. */
    fake.park_late = 1;
    nm_sfx_command(0xbe1701); nm_sfx_update();
    expect(live(1) == 8 && fake.patches == 0, "rpm 1: eight layers keyed on, no patch before they park (%u)", fake.patches);
    nm_sfx_update(); expect(fake.patches == 0, "still running: no patch");
    fake.park_late = 0; frame(); nm_sfx_update();
    expect(live(1) == 8 && fake.patches == 8, "rpm 1: eight layers keyed on and patched (%u, %u)", live(1), fake.patches);
    const uint16_t *v = layer_values(0);
    expect(v && v[AFX_FIELD_PITCH] == 0x1001 && v[AFX_FIELD_MIX] == 0x2001 && v[AFX_FIELD_DIRECT] == 0x3000, "layer 0 row 1");
    v = layer_values(6);
    expect(v && v[AFX_FIELD_PITCH] == 0x1601 && v[AFX_FIELD_MIX] == 0x2000, "layer 6: pitch by rpm, level by be34 (0)");
    nm_sfx_update(); expect(fake.patches == 8, "nothing changed: no patch");
    /* Two rpm values in one update: one patch per layer, PITCH and MIX only. */
    const unsigned p = fake.patches;
    nm_sfx_command(0xbe1702); nm_sfx_command(0xbe1703); nm_sfx_update();
    v = layer_values(1);
    expect(fake.patches == p + 8 && v && v[AFX_FIELD_PITCH] == 0x1103, "coalesced: one patch per layer (%u)", fake.patches - p);
    expect(fake.inst[resolve(sfx.layer[1].instance)].mask == ((1u << AFX_FIELD_PITCH) | (1u << AFX_FIELD_MIX) | (1u << AFX_FIELD_DIRECT)),
           "the first patch had all three words");
    /* Level of the opponent layers changes only their MIX. */
    const unsigned p2 = fake.patches;
    nm_sfx_command(0xbe342d); nm_sfx_update();
    expect(fake.patches == p2 + 1 && layer_values(6)[AFX_FIELD_MIX] == 0x202d, "be34: layer 6's MIX only");
    /* A full queue: put off, sent the next update. */
    fake.full_once = 1; nm_sfx_command(0xbe1704); nm_sfx_update();
    expect(sfx.stats.retries == 1 && layer_values(0)[AFX_FIELD_PITCH] == 0x1003, "queue full: layer 0 waits");
    nm_sfx_update(); expect(layer_values(0)[AFX_FIELD_PITCH] == 0x1004, "and is sent on the next update");
    /* Slip: layer 8 on at row 9 (DIRECT by row there), off again at 0. */
    nm_sfx_command(0xbe1909); nm_sfx_update();
    expect(layer_values(8) && layer_values(8)[AFX_FIELD_DIRECT] == 0x3011 && live(1) == 9, "slip 9: layer 8 keyed on");
    nm_sfx_command(0xbe1900); nm_sfx_update(); frame(); nm_sfx_update();
    expect(live(1) == 9 && audible() == 8 && layer_values(8)[AFX_FIELD_DIRECT] == 0 && layer_values(8)[AFX_FIELD_MIX] == 0xff00 &&
           !fake.engine_stops, "slip 0: layer 8 silent, still keyed");
    const unsigned slip_activations = fake.activations;
    nm_sfx_command(0xbe1909); nm_sfx_update();
    expect(audible() == 9 && layer_values(8)[AFX_FIELD_DIRECT] == 0x3011 && fake.activations == slip_activations,
           "slip 9 again: its words, no new key-on");
    nm_sfx_command(0xbe1900); nm_sfx_update();
    /* One-shots: a sequence, a note at a velocity, one without a flow, one refused. */
    const unsigned a = fake.activations;
    nm_sfx_command(0xae2109); nm_sfx_command(0x9e073f);
    expect(fake.activations == a + 2 && fake.last_gain == 0x7e && fake.gains == 1, "sequence and note started, velocity 3f gain 7e");
    nm_sfx_command(0x9e077f); expect(fake.gains == 1, "velocity 7f: no gain command");
    nm_sfx_command(0xae2177); nm_sfx_command(0x9e2000); nm_sfx_command(0x9e3f7f);
    expect(sfx.stats.missing == 2, "no flow: counted (%u); velocity 0 is no note", sfx.stats.missing);
    fake.refuse = 1; nm_sfx_command(0xae210c); expect(sfx.stats.dropped == 1, "refused: counted");
    nm_sfx_command(0xae1007); nm_sfx_command(0xbe1a10); expect(sfx.stats.missing == 2, "music commands are not effects");
    {   /* A track's phrase pack (sound.c streams sfx/tNN.afb, reads sfx/tNN.dsx): its phrases start as effects. */
        static unsigned char d[1024];
        const uint32_t keys[3] = {0xae2105, 0xae2111, 0xae2114};
        const uint32_t size = pack_dsx(d, keys, 3, 0x5151, 0x5252);
        const nm_sfx_stats_t before = sfx.stats;
        const unsigned flows = fake.flows_live;
        nm_sfx_command(0xae2111);
        expect(sfx.stats.missing == before.missing + 1, "no pack, no track loading: a phrase is without a flow");
        /* A track loads: its phrases asked for meanwhile wait (four at most). */
        nm_sfx_pack_loading(1);
        const unsigned a0 = fake.activations;
        nm_sfx_command(0xae2111); nm_sfx_command(0xae2199); nm_sfx_command(0xae2105); nm_sfx_command(0xae2177);
        nm_sfx_command(0xae2178);
        expect(fake.activations == a0 && sfx.held_count == 4 && sfx.stats.missing == before.missing + 2,
               "while it loads: four held, a fifth without a flow (%u held)", sfx.held_count);
        ++fake.banks_live; /* the pack's bank, streamed by sound.c */
        busy_every = 2; busy_answers = 0;
        expect(nm_sfx_pack(3, &(afx_bank_t){3001, {0x5151, 0x5252}, 512}, d, size) && sfx.pack_count == 3 &&
               fake.flows_live == flows + 3 && busy_answers > 0, "the pack is taken, through a busy lock (%u flows)", sfx.pack_count);
        busy_every = 0;
        expect(fake.activations == a0 + 2 && sfx.stats.held_starts == before.held_starts + 2 && !sfx.held_count &&
               sfx.stats.missing == before.missing + 4, "on its arrival the two it has start, the others are without a flow");
        nm_sfx_pack_loading(0);
        nm_sfx_command(0xae2114);
        expect(fake.activations == a0 + 3 && sfx.stats.pack_starts == before.pack_starts + 3, "its phrases start at once");
        nm_sfx_command(0xae2109);
        expect(fake.activations == a0 + 4 && sfx.stats.pack_starts == before.pack_starts + 3, "the race bank's own still do");
        /* The track goes while a phrase sounds: the phrase plays on and holds the bank; a load that needs the room
         * cuts it. */
        {
            const unsigned stops = fake.stops;
            frame(); nm_sfx_pack_retire();
            expect(!sfx.pack && fake.stops == stops && nm_sfx_pack_settling() && fake.released_bank == 3001,
                   "retired: its phrases play on (%u stops), its bank waits for them", fake.stops - stops);
            nm_sfx_command(0xae2114);
            expect(sfx.stats.missing == before.missing + 5, "a retired pack starts no phrase");
            nm_sfx_pack_cut();
            expect(fake.stops > stops && nm_sfx_pack_settling(), "cut: they stop");
            frame();
            expect(!nm_sfx_pack_settling() && fake.flows_live == flows && !fake.released_bank, "they have gone: the bank too");
            ++fake.banks_live;
            expect(nm_sfx_pack(3, &(afx_bank_t){3001, {0x5151, 0x5252}, 512}, d, size), "the pack again");
            nm_sfx_command(0xae2114);
        }
        /* Retired and never asked for its room: the phrase has five seconds of updates, then it is cut. */
        {
            const unsigned stops = fake.stops, cuts = sfx.stats.pack_cuts, age = fake_age;
            fake_age = 100000; /* a phrase that would sound for ever */
            frame(); nm_sfx_pack_retire();
            for (unsigned i = 0; i + 1 < SFX_PACK_GRACE; ++i) { frame(); nm_sfx_update(); }
            expect(fake.stops == stops && nm_sfx_pack_settling(), "in its grace the phrase plays on (%u stops)", fake.stops - stops);
            frame(); nm_sfx_update(); frame(); nm_sfx_update();
            fake_age = age;
            expect(fake.stops > stops && sfx.stats.pack_cuts == cuts + 1 && !nm_sfx_pack_settling() && sfx.stats.pack_hold >= SFX_PACK_GRACE,
                   "the grace over: cut, and the room is back (%u stops, held %u updates)", fake.stops - stops, sfx.stats.pack_hold);
            ++fake.banks_live;
            expect(nm_sfx_pack(3, &(afx_bank_t){3001, {0x5151, 0x5252}, 512}, d, size), "the pack a third time");
            nm_sfx_command(0xae2114);
        }
        /* The pack goes at once: a phrase still sounding stops, the flows go after it, then the bank. */
        frame(); nm_sfx_pack_release();
        expect(!sfx.pack && fake.stops > 0 && nm_sfx_pack_settling() && fake.released_bank == 3001,
               "released: its phrases stop, its bank waits for them");
        frame();
        expect(!nm_sfx_pack_settling() && fake.flows_live == flows && !fake.released_bank, "they have gone: the bank too");
        nm_sfx_command(0xae2114);
        expect(sfx.stats.missing == before.missing + 6, "without the pack its phrase has no flow again");
        /* A pack for another bank: refused, its bank released. */
        ++fake.banks_live;
        const int banks = fake.banks_live;
        expect(!nm_sfx_pack(4, &(afx_bank_t){3002, {0x7777, 0x5252}, 512}, d, size) && !sfx.pack && fake.banks_live == banks - 1,
               "a pack not for its bank is refused and its bank released");
        nm_sfx_pack_settling();
    }
    /* be507d: the effects stop, not the engine. */
    nm_sfx_command(0xbe507d); frame();
    expect(live(0) == 0 && audible() == 8, "be507d: effects stop (%u), engine stays (%u)", live(0), audible());
    nm_sfx_command(0xbe507e); nm_sfx_update(); expect(audible() == 8, "be507e: music only");
    nm_sfx_command(0xbe5000); nm_sfx_update(); frame();
    expect(audible() == 0 && live(1) == 9 && !fake.engine_stops, "be5000: the engine silent too, its layers keyed");
    const unsigned engine_activations = fake.activations;
    nm_sfx_command(0xbe1705); nm_sfx_update();
    expect(audible() == 8 && fake.activations == engine_activations && layer_values(0)[AFX_FIELD_PITCH] == 0x1005,
           "the next engine command: the layers' words again, no new key-on");
    nm_sfx_command(0xbe1700); nm_sfx_update(); frame();
    expect(audible() == 0 && live(1) == 9 && !fake.engine_stops, "rpm 0: layers silent, keyed (%u audible, %u keyed, %u stops)",
           audible(), live(1), fake.engine_stops);
    nm_sfx_command(0xbe1701); nm_sfx_update(); nm_sfx_command(0xae2109);
    nm_sfx_shutdown(wait_ms);
    expect(!sfx.up && !fake.flows_live && !fake.banks_live && !live(0) && !live(1), "shutdown frees everything (%u flows, %d banks)",
           fake.flows_live, fake.banks_live);

    if (argc > 1) {
        /* The real bank of recipes/build_sfx.sh: parsed, every flow uploaded, the engine table read. */
        memset(&fake, 0, sizeof(fake)); fake.generation = 1;
        expect(nm_sfx_init(argv[1]) && sfx.words, "%ssfx/race.* loads", argv[1]);
        unsigned controlled = 0;
        for (unsigned i = 0; i < sfx.count; ++i) controlled += sfx.entries[i].kind == SFX_LAYER;
        expect(controlled == 10, "ten engine layers (%u)", controlled);
        int samples = 1;
        for (unsigned l = 0; l < SFX_LAYERS; ++l) samples &= sfx.table[l].sample && sfx.table[l].sample < 0x200000u;
        /* 0x4c140 since the race bank lost the effects the original never sends (0x58100 before). */
        expect(samples && sfx.table[0].sample == 0x4c140u, "every layer's sample address read (layer 0 %05lx)",
               (unsigned long)sfx.table[0].sample);
        expect(sfx.table[0].word[WORD_PITCH][1] != sfx.table[0].word[WORD_PITCH][127], "layer 0: pitch rises with rpm");
        printf("assets %s: %u flows (%u engine layers), gains v1 %u v3f %u v7f %u\n", argv[1], sfx.count, controlled,
               sfx.gains[1], sfx.gains[0x3f], sfx.gains[0x7f]);
        if (argc > 2) replay(argv[2]);
        nm_sfx_shutdown(wait_ms);
        expect(!fake.flows_live && !fake.banks_live, "real bank: shutdown frees everything");
    }
    (void)controlled_keys_seen;
    char cmd[128]; snprintf(cmd, sizeof(cmd), "rm -r '%s'", root); if (system(cmd)) return 1;
    if (failures) return 1;
    puts("sfx check: missing bank, load, engine layers keyed on and patched with changed words only, coalescing, full queue, slip layer, gains, missing flows, refusals, a phrase pack (held requests, busy lock, release with a phrase sounding, wrong bank), effect stops, the engine silent and on again without a new key-on, shutdown: pass");
    return 0;
}
