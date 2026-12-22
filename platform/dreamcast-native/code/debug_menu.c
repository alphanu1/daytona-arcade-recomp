/* The debug menu (include/debug_menu.h, make NATIVE_DEBUG_MENU=1): enDjinn's menu with the game's rows. Outside the LTO
 * unit (Makefile). */
#ifdef NM_DEBUG_MENU
#include <enDjinn/enj_enDjinn.h>
#include <enDjinn/enj_debug_menu.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "debug_menu.h"
#include "game_save.h"
#include "render/scene/draw_distance.h"
#include "steer_curve.h"

#if !defined(NATIVE_RACE_SCRIPT) && !defined(NATIVE_DRIVING_TEST)
#define NM_MENU_STEERING 1 /* the pad's steering table (steer_curve.h); a scripted race never reads the pad */
/* Power-on values: the build's (local.cfg.mk NATIVE_STEER_CURVE, NATIVE_STEER_DEADZONE). */
static float steer_curve = (float)NM_STEER_CURVE;
static int steer_deadzone = NM_STEER_DEADZONE;
/* Held back until the menu closes (apply_on_close): the table is rebuilt between frames, never in a tick. */
static void steer_change(enj_menu_row_t *row, void *data) {
    (void)row;
    (void)data;
    steer_curve = roundf(steer_curve * 10.0f) / 10.0f; /* the 0.1 steps without the float sum's drift */
    nm_practice_menu_steer(steer_curve, steer_deadzone);
}
#else
#define NM_MENU_STEERING 0
#endif

/* The races (include/debug_menu.h): asked for here, taken by the scene once the menu has closed. */
static enj_debug_menu_t menu;
static const char *const course_labels[] = {"Beginner", "Advanced", "Expert"};
static const int course_slots[] = {0, 2, 1}; /* the labels' slots 501460 */
static int race_course;                      /* index into course_labels */
static const char restart_help[] = "A: this race again from its start, as a new race on the course (transmission "
                                   "kept). The menu closes; the race loads first.";
static const char restart_off_help[] = "In a race only, before its results: here A does nothing.";
static const char course_help[] = "Left/right: the course; A: a new race there from its start (in a race its "
                                  "transmission, else the build's). The menu closes; the course loads first.";
static const char course_off_help[] = "This build cannot race that course: A does nothing.";
static void race_asked(enj_menu_row_t *row, int course) {
    if (!nm_practice_menu_race(course)) {
        row->help = course < 0 ? restart_off_help : course_off_help;
        return;
    }
    menu.closing = 1; /* as B does: it closes once every button is released, and the scene takes the race */
}
static void restart_press(enj_menu_row_t *row, void *data) {
    (void)data;
    race_asked(row, -1);
}
static void course_press(enj_menu_row_t *row, void *data) {
    (void)data;
    race_asked(row, course_slots[race_course]);
}
static void course_change(enj_menu_row_t *row, void *data) {
    (void)data;
    row->help = course_help;
}

#if NM_FAR_DIRECT
static const char *const draw_distance_labels[] = {"Arcade", "Enhanced"};
#endif
static enj_menu_row_t rows[] = {
    {.name = "Restart race", .help = restart_help, .on_press = restart_press},
    {.name = "Race on",
     .help = course_help,
     .type = ENJ_MENU_CHOICE,
     .choice = {.value = &race_course, .labels = course_labels, .count = 3},
     .on_change = course_change,
     .on_press = course_press},
#if NM_FAR_DIRECT
    {.name = "Draw distance",
     .help = "Arcade: the arcade's 5x5 window of cells. Enhanced: also the far blocks and world objects this road "
             "section sees past it. Render only.",
     .type = ENJ_MENU_CHOICE,
     .choice = {.value = &nm_draw_distance, .labels = draw_distance_labels, .count = 2}},
#endif
#if NM_MENU_STEERING
    {.name = "Steering curve",
     .help = "The stick's travel past the dead zone raised to this power: 1 linear, higher finer near the centre. "
             "Applied when the menu closes.",
     .type = ENJ_MENU_FLOAT,
     .real = {.value = &steer_curve, .min = 1.0f, .max = 4.0f, .step = 0.1f, .format = "%.1f"},
     .on_change = steer_change,
     .apply_on_close = 1},
    {.name = "Dead zone",
     .help = "Stick counts (of 127) around the centre that read as straight ahead. Applied when the menu closes.",
     .type = ENJ_MENU_INT,
     .integer = {.value = &steer_deadzone, .min = 0, .max = 40, .step = 1},
     .on_change = steer_change,
     .apply_on_close = 1},
#endif
    {.name = NULL}, /* (keeps the array non-empty; not counted) */
};
#define NM_MENU_ROWS ((int)(sizeof(rows) / sizeof(rows[0])) - 1)

static void menu_behind(void *data) {
    (void)data;
    nm_practice_menu_behind();
}

/* The rows of the held scene: the restart's help says where it works, the course starts at the scene's own. */
static void menu_open(void *data) {
    (void)data;
    rows[0].help = nm_practice_menu_in_race() ? restart_help : restart_off_help;
    rows[1].help = course_help;
    const int slot = (int)nm_practice_menu_course();
    for (int i = 0; i < 3; ++i)
        if (course_slots[i] == slot) race_course = i;
}

#if NM_MENU_STEERING
/* The player's settings (include/settings.h) the rows hold, in the save's units. */
static nm_settings_t menu_settings(void) {
    nm_settings_t s = *nm_game_settings();
#if NM_FAR_DIRECT
    s.draw_distance = (uint8_t)nm_draw_distance;
#endif
    const long tenths = lroundf(steer_curve * 10.0f);
    s.steer_curve = (uint8_t)NM_SETTINGS_CLAMP(tenths, NM_STEER_CURVE_TENTHS_MIN, NM_STEER_CURVE_TENTHS_MAX);
    s.steer_deadzone = (uint8_t)NM_SETTINGS_CLAMP(steer_deadzone, 0, NM_STEER_DEADZONE_MAX);
    return s;
}

void nm_debug_menu_settings_boot(void) {
    const nm_game_save_status_t status = nm_game_save_status();
    if (status.boot != NM_SAVE_OK) return; /* no save: the build's power-on values */
    const nm_settings_t *s = nm_game_settings();
#if NM_FAR_DIRECT
    nm_draw_distance = s->draw_distance;
#endif
    steer_curve = (float)s->steer_curve / 10.0f;
    steer_deadzone = s->steer_deadzone;
    nm_practice_menu_steer(steer_curve, steer_deadzone);
    printf("Native debug menu: the saved draw distance and steering applied\n");
}
#endif

static void menu_close(void *data) {
    (void)data;
    nm_practice_menu_resume();
#if NM_MENU_STEERING
    /* A changed row: the save's settings and a write, as the settings screen's START (the writer's thread; the
     * scene's next frame never waits for it). Never while the menu is open. */
    const nm_settings_t s = menu_settings();
    if (memcmp(&s, nm_game_settings(), sizeof(s)) && nm_game_settings_set(&s)) nm_game_save_request();
#endif
}

static enj_debug_menu_t menu = {
    .title = "Daytona USA debug menu",
    .rows = rows,
    .row_count = NM_MENU_ROWS,
    .draw_behind = menu_behind,
    .on_open = menu_open,
    .on_close = menu_close,
};

/* enDjinn's test of the combination (both triggers) and the game's: a scene whose frame the menu can hold. */
static void menu_open_on_triggers(enj_ctrlr_state_t *cstate) {
    if (cstate->ltrigger < 128 || cstate->rtrigger < 128 || !nm_practice_menu_can_open()) return;
    (void)enj_debug_menu_open(cstate);
}

void nm_debug_menu_init(void) {
#if defined(NATIVE_RACE_SCRIPT) || defined(NATIVE_DRIVING_TEST)
    /* A scripted race reads no pad, the menu neither: a pad at the console cannot change the run's checkpoints
     * (NATIVE_DIAG_MENU_RACE asks for the menu's races there). */
    return;
#endif
    if (NM_MENU_ROWS <= 0) return;
    enj_debug_menu_set(&menu);
    enj_state_get()->debug_menu_open = menu_open_on_triggers;
}
#endif
