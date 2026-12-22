/* Sound effects and voices on the AICA through AICAflow; include/audio/sound.h owns AICAflow
 * and hands every command here before its music rules.
 *
 * Assets (recipes/build_sfx.sh, ROM-derived): ASSET_ROOT/sfx/race.afb (one sample bank) and
 * race.dsx (tools/prepare_sfx.cpp pack: a directory sorted by command, the velocity gains, the
 * engine table and one AFX flow per entry, all bound to race.afb). Loaded once at start-up,
 * before any music, so the bank sits at the bottom of the AICA arena and the recordings above it.
 *
 * What the original's commands do here (src/runtime/native_sound_sequencer.cpp is the model):
 *  - ae20xx..ae22xx, a sequence: its flow is started. A new start leaves earlier ones sounding,
 *    as the board leaves a replaced sequence's voices.
 *  - 9xnnvv (vv nonzero), a note of the effect kit: its flow, at the gain of velocity vv.
 *  - be16..be1f, be34..be37, the engine controllers: the board's update_engines on ten
 *    controlled flows (engine rpm x6, opponent left/right, slip, skid). The words change in
 *    nm_sfx_update, once per updater call and only those that changed (afx_instance_patch).
 *  - be507d: every effect stops (not the engine); other be50xx except 7e: the engine too.
 * The announcer's phrases come in packs, one per music track (ASSET_ROOT/sfx/tNN.afb + tNN.dsx, recipes/
 * sfx-banks.txt): the phrases the original asks for while that track plays. include/audio/sound.h loads a track's
 * pack into AICA RAM with the track and hands it over here (nm_sfx_pack); its phrases then start as any effect,
 * and go with the track. Commands without a flow in the race bank or the pack are counted only.
 * Every call comes from the enDjinn updater thread. */
#ifndef NM_AUDIO_SFX_H
#define NM_AUDIO_SFX_H

#include <stdint.h>
#include <aicaflow/bank.h>

typedef struct {
    unsigned flows;        /* flows resident */
    unsigned started;      /* one-shot flows started */
    unsigned missing;      /* effect commands without a flow in the bank */
    unsigned dropped;      /* starts AICAflow refused (no channel or slot) */
    unsigned patches;      /* engine patches sent */
    unsigned retries;      /* engine patches or stops put off to the next update (busy, queue full) */
    unsigned layer_starts; /* engine layers keyed on */
    unsigned packs;        /* phrase packs taken */
    unsigned pack_flows;   /* flows of the last pack */
    unsigned pack_starts;  /* phrases started from the packs */
    unsigned held_starts;  /* of those, requested while their pack loaded */
    unsigned pack_cuts;    /* times a pack's phrases were stopped (release, a load's need, the grace over) */
    unsigned pack_hold;    /* longest a retired pack held its AICA RAM, in updates */
    unsigned pack_free;    /* longest from a cut (or the retirement, when nothing was cut) to the RAM being back, in updates */
} nm_sfx_stats_t;

/* After afx_init. asset_root ends in '/'. 0: no effects (reported); the music is unaffected. */
int nm_sfx_init(const char *asset_root);
#ifdef NM_SPLASH
/* make NATIVE_SPLASH=1: before the splash and without AICAflow, the heap blocks nm_sfx_init keeps (the engine table
 * and the flows' directory, sized from ASSET_ROOT/sfx/race.dsx), so that they lie below the assets loaded behind
 * the splash. nm_sfx_init then fills them. 0: nothing reserved (nm_sfx_init allocates, and reports a bad file). */
int nm_sfx_reserve(const char *asset_root);
#endif
/* One packed command (status in bits 23..16). Music commands are ignored here. */
void nm_sfx_command(uint32_t command);
/* Once per updater call: the engine layers' changes. */
void nm_sfx_update(void);
/* Stops everything, waits (wait_ms, at most about a second) until AICAflow has freed the
 * instances, then frees the flows and the bank. Before afx_shutdown. */
void nm_sfx_shutdown(void (*wait_ms)(unsigned));
const nm_sfx_stats_t *nm_sfx_stats(void);
/* sound.c: music track `track`'s phrase pack, its sfx/tNN.afb streamed into bank, its sfx/tNN.dsx in dsx (size
 * bytes; the caller frees it). Takes the bank either way; an earlier pack is released first. 1: its phrases play
 * from now on. */
int nm_sfx_pack(unsigned track, const afx_bank_t *bank, const unsigned char *dsx, uint32_t size);
/* The pack goes at once: its phrases still sounding stop, its flows and bank are released. */
void nm_sfx_pack_release(void);
/* The pack goes with its track: its flows and bank are released, a phrase still sounding plays to its end and
 * holds the pack's AICA RAM until then (nm_sfx_pack_settling), at most five seconds of updates: then it is cut. */
void nm_sfx_pack_retire(void);
/* The phrases of the pack still sounding stop: a load that needs a retired pack's room takes it. */
void nm_sfx_pack_cut(void);
/* sound.c: 1 while a track loads, 0 when it is resident or dropped. Meanwhile up to four requests without a flow
 * wait for its pack (the original asks for a scene's first phrase with its music): they start when it arrives. */
void nm_sfx_pack_loading(int on);
/* 1 while a released pack's bank still takes AICA RAM (a phrase sounding or stopping): a load waits for the room. */
int nm_sfx_pack_settling(void);

#endif
