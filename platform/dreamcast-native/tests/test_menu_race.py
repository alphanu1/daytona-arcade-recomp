"""The debug menu's races (include/debug_menu.h): where the restart and the course jump are allowed, and that both
enter the race as the title's start does (the AUTO_START=1 race of power-on), after the scene's renderer is gone."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
game = (root / "code/practice.c").read_text()
menu = (root / "code/debug_menu.c").read_text()

# B alone no longer resets the race; the session reset is the race load's alone.
assert "practice_reset_session(NULL)" not in game
assert game.count("practice_reset_session(") == 2  # its definition and practice_race_load's call
load = game.split("static int practice_race_load(const char *stage) {", 1)[1].split("\n}\n", 1)[0]
assert "practice_reset_session(" in load
# Both updaters take an asked race first, and only the menu's request asks for one.
for name in ("static void practice_update(void *unused) {", "static void practice_demo_update(void *unused) {"):
    head = game.split(name, 1)[1].split("const uint64_t now", 1)[0]
    assert "if (practice_menu_request && practice_menu_take()) return;" in head.replace("if(", "if (") or \
        "if(practice_menu_request && practice_menu_take()) return;" in head, name
assert len(re.findall(r"practice_menu_request=practice_menu_scene;", game)) == 1

enter = game.split("static int practice_race_enter(", 1)[1].split("\n/* The select's race entry", 1)[0]
enter = "static int practice_race_enter(" + enter
assert enter.count("practice_race_load(") == 1 and "practice_race_enter(transmission," in enter
raceable = "static int practice_course_raceable(" + \
    game.split("static int practice_course_raceable(", 1)[1].split("\n/* A scene's own first pass", 1)[0]
scenes = "enum { PRACTICE_MENU_NONE" + \
    game.split("enum { PRACTICE_MENU_NONE", 1)[1].split("#ifdef NM_DIAG_MENU_RACE_TICK\n/* make", 1)[0]

source = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#define NATIVE_RACE_SCRIPT 1 /* the title's pad chord is not part of this test */
#define NM_RACE_VIEW_DATA 1
#define NM_RACE_START_COURSES 7u
#define NM_PODIUM_COURSES 5u /* course 1 (Expert) lacks its podium: not raceable */
#define NM_MUSIC_GAME_START 0xae1001u
enum { PRACTICE_TRANSMISSION=0 };
typedef struct { int unused; } nm_frame_clock_t;
typedef struct { const void *tracks; } nm_race_course_start_t;
typedef struct { const void *stages; } nm_podium_course_t;
static const int data=1;
static const nm_race_course_start_t nm_race_course_starts[3]={{&data},{&data},{&data}};
static const nm_podium_course_t nm_podium_courses[3]={{&data},{&data},{&data}};
typedef struct { int id; } enj_mode_t;
static enj_mode_t practice_mode={1},practice_demo_mode={2},title_mode={3};
static const enj_mode_t *top=&practice_mode;
static const enj_mode_t *enj_mode_get(void) { return top; }
typedef struct {
    int failed,inspect_paused,attract_active;
    uint64_t last_us,update_max_us,frame_window_us,work_last_us,work_window_us,render_window_us;
    unsigned intervals,frame_tenths_ms,work_tenths_ms,render_tenths_ms,late_frames,transmission,course;
    size_t late_flip,late_vblank;
    nm_frame_clock_t frame_clock;
    struct { unsigned phase; } podium,race;
    struct { unsigned mode; } results;
    struct { uint32_t ticks; } state;
} scene_t;
static scene_t practice;
static const char *practice_root="/pc/";
static unsigned practice_race_course;
static int practice_menu_request;
/* The race load (practice_race_load): what it is entered with. */
static scene_t entered;
static unsigned entered_course,loads,releases,released_before_load,attract_off,sounds;
static int practice_race_load(const char *stage) {
    (void)stage;entered=practice;entered_course=practice_race_course;++loads;released_before_load=releases;return 1;
}
static void nm_practice_render_release(void) { ++releases; }
static void nm_attract_2d_off(void) { ++attract_off; }
static void nm_sound_command(uint32_t command) { (void)command;++sounds; }
''' + raceable + enter + scenes + r'''
/* A scene left in the middle: every field the entry resets holds something else. */
static void dirty(int attract,unsigned phase,unsigned transmission,unsigned course) {
    memset(&practice,0x5a,sizeof(practice));
    practice.failed=0;practice.attract_active=attract;practice.podium.phase=0;practice.results.mode=0;
    practice.race.phase=phase;practice.transmission=transmission;practice.course=course;practice.state.ticks=3000;
    practice_race_course=course;
}
int main(void) {
    /* The title's start (and AUTO_START=1's power-on race): the reference. */
    dirty(0,22,0,0);
    assert(nm_practice_restart_from_title() && loads==1 && sounds==1);
    const scene_t title=entered;
    assert(!title.attract_active && !title.intervals && !title.last_us && !title.late_flip && !title.inspect_paused);
    /* The restart in the race, phases 20..24: the same entry, the transmission kept. */
    for(unsigned phase=20;phase<=24;++phase) for(unsigned manual=0;manual<2;++manual) {
        dirty(0,phase,manual,0);top=&practice_mode;
        assert(nm_practice_menu_can_open() && nm_practice_menu_in_race() && nm_practice_menu_course()==0);
        assert(nm_practice_menu_race(-1) && practice_menu_request);
        const unsigned before=loads,release=releases;
        assert(practice_menu_take() && loads==before+1 && releases==release+1 && released_before_load==releases);
        assert(!practice_menu_request && entered_course==0 && entered.transmission==manual && !practice.failed);
        scene_t want=title;want.transmission=manual;want.race.phase=phase;
        assert(!memcmp(&entered,&want,sizeof(want))); /* every field as the title's start leaves it */
    }
    assert(sounds==1); /* no game start sound: only the race's own music (practice_race_load) */
    /* A jump from the race to Advanced (slot 2): that course, the transmission kept, no 2D layer to turn off. */
    dirty(0,23,1,0);top=&practice_mode;attract_off=0;
    assert(nm_practice_menu_can_open() && nm_practice_menu_race(2) && practice_race_course==0);
    assert(practice_menu_take() && entered_course==2 && practice_race_course==2 && entered.transmission==1 && !attract_off);
    /* From the record's hand-off on (25: results, podium's end, 26..29): nothing opens, nothing is asked. */
    for(unsigned phase=25;phase<=29;++phase) {
        dirty(0,phase,0,0);top=&practice_mode;
        assert(!nm_practice_menu_can_open() && !nm_practice_menu_race(-1) && !nm_practice_menu_race(0));
        assert(!practice_menu_request);
    }
    dirty(0,22,0,0);practice.podium.phase=27;assert(!nm_practice_menu_can_open());
    dirty(0,22,0,0);practice.results.mode=1;assert(!nm_practice_menu_can_open());
    dirty(0,22,0,0);practice.failed=1;assert(!nm_practice_menu_can_open());
    dirty(0,22,0,0);top=&title_mode;assert(!nm_practice_menu_can_open());
    /* The attract: no restart; a course, with the build's transmission and its 2D layer off. */
    dirty(1,0,1,2);top=&practice_mode;attract_off=0;
    assert(nm_practice_menu_can_open() && !nm_practice_menu_in_race() && nm_practice_menu_course()==2);
    assert(!nm_practice_menu_race(-1) && !practice_menu_request);
    assert(nm_practice_menu_race(0) && practice_menu_take() && entered_course==0 && attract_off==1);
    assert(entered.transmission==PRACTICE_TRANSMISSION && !entered.attract_active);
    /* The V.R. demo: the same. */
    dirty(0,22,1,2);top=&practice_demo_mode;attract_off=0;
    assert(nm_practice_menu_can_open() && !nm_practice_menu_in_race() && !nm_practice_menu_race(-1));
    assert(nm_practice_menu_race(2) && practice_menu_take() && entered_course==2 && attract_off==1);
    assert(entered.transmission==PRACTICE_TRANSMISSION);
    /* A course the build cannot race: refused, the next race's course unchanged. */
    dirty(0,22,0,0);top=&practice_mode;
    assert(nm_practice_menu_can_open() && !nm_practice_menu_race(1) && !practice_menu_request && practice_race_course==0);
    assert(!nm_practice_menu_race(3) && !practice_menu_request);
    /* Asked in the race, but the updater that takes it is another scene's: dropped, nothing loaded or released. */
    dirty(0,22,0,0);top=&practice_mode;
    assert(nm_practice_menu_can_open() && nm_practice_menu_race(-1));
    top=&title_mode;{
        const unsigned before=loads,release=releases;
        assert(!practice_menu_take() && loads==before && releases==release && !practice_menu_request);
    }
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="daytona-menu-race-") as tmp:
    path = Path(tmp)
    (path / "check.c").write_text(source)
    subprocess.run([os.environ.get("HOST_CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", "-fsanitize=address,undefined", str(path / "check.c"),
                    "-o", str(path / "check")], check=True)
    subprocess.run([str(path / "check")], check=True)

# The menu's rows: the restart and the course choice first, labels by name in the slots 0 Beginner, 2 Advanced, 1 Expert.
rows = menu.split("static enj_menu_row_t rows[] = {", 1)[1].split("};", 1)[0]
assert rows.index('"Restart race"') < rows.index('"Race on"') < rows.index('"Draw distance"')
assert 'static const char *const course_labels[] = {"Beginner", "Advanced", "Expert"};' in menu
assert "static const int course_slots[] = {0, 2, 1};" in menu
assert "race_asked(row, -1);" in menu and "race_asked(row, course_slots[race_course]);" in menu
assert ".on_open = menu_open," in menu
print("PASS: the menu's restart (race phases 20..24) and course jump (race, attract, V.R. demo) enter the race as "
      "the title's start does")
