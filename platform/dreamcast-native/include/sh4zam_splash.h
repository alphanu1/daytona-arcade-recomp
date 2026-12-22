#ifndef DAYTONA_NATIVE_SH4ZAM_SPLASH_H
#define DAYTONA_NATIVE_SH4ZAM_SPLASH_H
/* make NATIVE_SH4ZAM_SPLASH=1 (local.cfg.mk; the default where NATIVE_SPLASH=1): the third splash at power-on, after
 * AICAflow's (include/boot_splash.h), for SH4ZAM, the SH4 math library the port's renderer runs on. Its 384x256
 * "GAINZ / POWERED BY SH4ZAM" art (include/sh4zam_logo.h, tools/sh4zam_logo.py) as a cloud of points: a chaos of
 * clumps, streams and loose points, each on an orbit (code/sh4zam_splash.c), gathers into the logo on a flat plane,
 * every point textured with the block of the art it stands for from the start, and holds the art exactly as Sonic
 * Adventure's splash draws it (300 x 200 on black). All of its math is SH4ZAM's: the view in XMTRX (screen,
 * perspective, translation, rotations) and every point through it, the trig (FSCA), FSRRA's reciprocals and roots,
 * the easing, shz_memcpy and shz_memset. The pad plays with it (code/sh4zam_splash.c says what each input does).
 *
 * The scene load behind the splashes goes on in its frames as in the others': one pvr_wait_ready a frame, the
 * frame's idle time, where the load's job runs. Silent: the splashes' AICAflow is done, and the game's sound loads
 * after them.
 *
 * VRAM: the art's 512 x 256 RGB565 texture (256 KiB), for the splash's length. Heap: the orbits' table
 * (memalign(32), 48 bytes a point) and, while the texture is made, the art's unpacked indices (96 KiB), all freed.
 * The points are recomputed every frame and written straight to the TA, one opaque textured sprite each, a sprite
 * header per block size (two a batch of 32 while the cloud turns: its far half dimmer). */
#include <stdbool.h>
#include <stdint.h>

/* Plays the splash on the screen AICAflow's splash left, background FROM (0xRRGGBB), and fades it out to TO. It
 * holds the logo until READY(USER) is true; START or A skips it from then on (asked before, it fades out as soon
 * as READY is true). Prints a line of its numbers. Returns its length in microseconds. */
uint64_t nm_sh4zam_splash_run(bool (*ready)(void *), void *user, uint32_t from, uint32_t to);
#endif
