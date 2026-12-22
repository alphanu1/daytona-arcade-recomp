#!/usr/bin/env zsh
# Convert the Daytona USA soundtrack into AICAflow assets: one AFB sample bank and one AFX control flow per track,
# except the race pieces t03, t04 and t05, which are AFM songs (recipes/music.afbm).
#
#   zsh platform/dreamcast-native/recipes/build_music.sh ARCHIVE OUTDIR [--adpcm] [--gain-db DB] [--aicaflow DIR]
#   zsh platform/dreamcast-native/recipes/build_music.sh --from-rom ROMSET.zip OUTDIR [--keep-vgm DIR] [--ymfm DIR] [...]
#
# ARCHIVE  vgmrips' "Daytona USA (Sega Model 2)" pack: the 45 VGZ logs of the Model 1 sound board's MultiPCMs.
#          Download it in a browser from https://vgmrips.net/packs/pack/daytona-usa-sega-model-2 (the file is
#          https://vgmrips.net/files/Arcade/SegaSys/Daytona_USA_%28Sega_Model_2%29.zip); vgmrips puts a proof-of-work
#          bot check in front of its files, so this script does not fetch it. Only that archive is accepted
#          (sha256 ac086fd5a246a9cfc125374dd43084d35e0d79dd7ef837b0bdf04784035234a2, 13,639,027 bytes).
# --from-rom ROMSET.zip  instead of ARCHIVE: the same 45 logs made from the daytona93 set's sound ROMs (MAME
#          layout, CRC-checked: tools/extract_sound_roms.py). Its sound program, recompiled by tools/m2sndrecomp
#          --cycles, runs on the native sound board (src/runtime/sound_board.*) and plays each track's command
#          (include/audio/music_map.h) as vgmrips recorded it (recipes/music-capture.tsv); tools/render_music.cpp
#          logs the music chip's writes, and the songs are cut where recipes/music-rom.afbm says. About 2 minutes.
#          The outputs are compared with recipes/music-rom-expected.sha256: they are not byte-identical to the
#          archive's (writes land a few samples from the recording's; see recipes/README.md, Music).
# OUTDIR   output directory (keep it under the ignored build/); OUTDIR/music is made from scratch on every run.
# --adpcm  AICA ADPCM samples instead of AICAforge's default PCM8: half the bank (Sky High 1,576,173 -> 788,647
#          bytes). A budget option: its outputs do not match music-expected.sha256.
# --gain-db DB  sample gain (AICAforge's default -6.4 dB); other values do not match music-expected.sha256.
# --aicaflow DIR  AICAflow checkout with AICAforge initialised (default: extern/aicaflow from platform/dreamcast-native/scripts/fetch_aicaflow.sh).
# --keep-vgm DIR  with --from-rom: keep the rendered logs ("NN TITLE.vgm") in DIR, with DIR/music.afbm, the map they
#          convert with (ROM-derived: keep it in build/).
# --ymfm DIR  with --from-rom: ymfm's checkout (default: extern/ymfm from scripts/setup.py), the YM3438 whose timer
#          paces the sound program.
#
# Needs: platform/dreamcast-native/scripts/fetch_aicaflow.sh run once, a C11 compiler and zlib headers (AICAforge's native tools), unzip; with
# --from-rom also a C++20 compiler, python3 and extern/ymfm (scripts/setup.py). No Dreamcast toolchain: nothing here
# runs on the target.
#
# Outputs (game-derived: never commit them):
#   OUTDIR/music/tNN.afx     AICA control flow of track NN (01..45, the archive's numbering), bound to tNN.afb
#   OUTDIR/music/tNN.afb     its sample bank
#   OUTDIR/music/tNN.afc     seek checkpoints (SH4 RAM only); tNN.afv: visualisation data for tools, not the game
#   OUTDIR/music/tNN.afm     instead of the three above for a song of recipes/music.afbm (t03-t05; firmware ABI 14)
#   OUTDIR/music/tracks.tsv  track, stem, title, sample coding, AFX (or AFM) and AFB bytes
#   OUTDIR/outputs.sha256    sha256 of every file in music/; compared with recipes/music-expected.sha256 at the end
#                            (music-rom-expected.sha256 with --from-rom)
emulate -L zsh
setopt err_exit pipe_fail no_unset
zmodload zsh/datetime
zmodload -F zsh/stat b:zstat

SELF=${0:A}
RC=${SELF:h}
REPO=${RC:h:h:h}
ARCHIVE_SHA256=ac086fd5a246a9cfc125374dd43084d35e0d79dd7ef837b0bdf04784035234a2
TRACKS=45
# recipes/music.afbm says how each track is converted (afx_vgm --map): the race pieces t03-t05 are AICAflow songs
# whose part A is stored once (101,568, 51,762 and 73,977 bytes less control than the recordings' flows), and
# every bank is trimmed to the sample frames its notes read.
MAP=$RC/music.afbm

usage() { sed -n '2,41p' $SELF | sed 's/^# \{0,1\}//'; exit 2; }
FROM_ROM=0
[[ ${1:-} == --from-rom ]] && { FROM_ROM=1; shift; }
(( $# >= 2 )) || usage
ARCHIVE=${1:A}; OUT=${2:A}; shift 2
AF=$REPO/extern/aicaflow; ADPCM=0; GAIN=""; KEEP_VGM=""; YMFM=$REPO/extern/ymfm
while (( $# )); do
  case $1 in
    --adpcm) ADPCM=1;;
    --gain-db) GAIN=$2; shift;;
    --aicaflow) AF=${2:A}; shift;;
    --keep-vgm) (( FROM_ROM )) || usage; KEEP_VGM=${2:A}; shift;;
    --ymfm) (( FROM_ROM )) || usage; YMFM=${2:A}; shift;;
    *) usage;;
  esac
  shift
done
if (( FROM_ROM )); then
  [[ -f $ARCHIVE ]] || { print -u2 -r -- "ROM set $ARCHIVE not found"; exit 2; }
  [[ -f $YMFM/src/ymfm_opn.cpp ]] || { print -u2 -r -- "no ymfm at $YMFM: run scripts/setup.py (or pass --ymfm DIR)"; exit 2; }
  command -v python3 >/dev/null || { print -u2 -r -- "python3 not found"; exit 2; }
else
  [[ -f $ARCHIVE ]] || { print -u2 -r -- "archive $ARCHIVE not found (download it in a browser: see the header of this script)"; exit 2; }
  sum=$(shasum -a 256 $ARCHIVE | cut -c1-64)
  [[ $sum == $ARCHIVE_SHA256 ]] || { print -u2 -r -- "archive sha256 $sum is not vgmrips' Daytona USA pack ($ARCHIVE_SHA256)"; exit 2; }
fi
[[ -f $AF/dependencies/AICAforge/Makefile ]] || { print -u2 -r -- "no AICAflow/AICAforge at $AF: run platform/dreamcast-native/scripts/fetch_aicaflow.sh"; exit 2; }
command -v unzip >/dev/null || { print -u2 -r -- "unzip not found"; exit 2; }

START=$EPOCHREALTIME
mkdir -p $OUT/logs
print -r -- "-- AICAforge tools and the AICAflow validator ($AF)"
{ make -C $AF authoring && make -C $AF/driver build/afx_validate; } > $OUT/logs/tools.log 2>&1 \
  || { tail -20 $OUT/logs/tools.log; exit 1; }
VGM=$AF/dependencies/AICAforge/build/afx_vgm
VALIDATE=$AF/driver/build/afx_validate

rm -rf $OUT/work $OUT/music
mkdir -p $OUT/work/vgz $OUT/music
if (( FROM_ROM )); then
  # The sound images (ROM data, deleted with work/), the recompiled sound program and the renderer.
  DN=$REPO/platform/dreamcast-native; S=$REPO/src; B=$OUT/work/bin; Y=$YMFM/src
  print -r -- "-- sound images, the recompiled sound program and render_music"
  mkdir -p $B
  { python3 -I $DN/tools/extract_sound_roms.py $ARCHIVE $OUT/work/sound
    c++ -std=c++20 -O2 -I$S $REPO/tools/m2sndrecomp/main.cpp $S/m68k/decode.cpp $S/m68k/reach.cpp -o $B/m2sndrecomp
    $B/m2sndrecomp $OUT/work/sound/sound_program.bin $B/snd_gen.cpp --cycles
    objs=()
    for src in $DN/tools/render_music.cpp $S/runtime/sound_board.cpp $S/runtime/multipcm.cpp $S/runtime/snd_cpu.cpp \
               $B/snd_gen.cpp $Y/ymfm_opn.cpp $Y/ymfm_adpcm.cpp $Y/ymfm_ssg.cpp; do
      objs+=($B/${src:t:r}.o)
      c++ -std=c++20 -O2 -w -I$S -I$Y -c $src -o $objs[-1] &
    done
    wait
    for o in $objs; do [[ -f $o ]] || { print -r -- "not compiled: $o"; exit 1; }; done
    c++ $objs -o $B/render_music
  } > $OUT/logs/render-tools.log 2>&1 || { tail -20 $OUT/logs/render-tools.log; exit 1; }
  print -r -- "-- playing the $TRACKS tracks (recipes/music-capture.tsv)"
  $B/render_music $OUT/work/sound $RC/music-capture.tsv $OUT/work/vgz > $OUT/logs/render.log
  rm -rf $OUT/work/sound $B/snd_gen.cpp
  # The song cuts of music.afbm are the logs' ms; the renders land a few ms off them, so their own cuts
  # (recipes/music-rom.afbm, the same key-ons in each section) replace music.afbm's section lines.
  awk 'NR == FNR { if ($1 == "section") cut[$2 " " $3] = $0; next }
       $1 == "section" { if (!(($2 " " $3) in cut)) { print "no ROM cut for " $2 " " $3 > "/dev/stderr"; exit 1 }
                         print cut[$2 " " $3]; next }
       { print }' $RC/music-rom.afbm $RC/music.afbm > $OUT/work/music.afbm
  MAP=$OUT/work/music.afbm
  sources=($OUT/work/vgz/*.vgm(N))
  if [[ -n $KEEP_VGM ]]; then rm -rf $KEEP_VGM; mkdir -p $KEEP_VGM; cp $sources $MAP $KEEP_VGM/; fi
else
  unzip -q -j $ARCHIVE '*.vgz' -d $OUT/work/vgz
  sources=($OUT/work/vgz/*.vgz(N))
fi
(( ${#sources} == TRACKS )) || { print -u2 -r -- "expected $TRACKS logs, found ${#sources}"; exit 1; }

opts=(--map $MAP); (( ADPCM )) && opts+=(--adpcm); [[ -n $GAIN ]] && opts+=(--gain-db $GAIN)
coding=pcm8; (( ADPCM )) && coding=adpcm
print -r -- "-- converting $TRACKS tracks ($coding${GAIN:+, gain $GAIN dB})"
print -r -- $'track\tstem\ttitle\tcoding\tafx_bytes\tafb_bytes' > $OUT/music/tracks.tsv
for src in $sources; do
  name=${src:t:r}; num=${name%% *}; title=${name#* }
  [[ $num == <01-99> && ${#num} == 2 ]] || { print -u2 -r -- "unexpected archive member ${src:t}"; exit 1; }
  stem=t$num
  [[ ! -e $OUT/music/$stem.afb ]] || { print -u2 -r -- "two archive members numbered $num"; exit 1; }
  flow=$OUT/music/$stem.afx
  grep -q "^order[[:space:]][[:space:]]*${stem}[[:space:]]" $MAP && flow=$OUT/music/$stem.afm  # a song (music.afbm)
  $VGM $src $flow $opts >> $OUT/logs/convert.log
  $VALIDATE $flow >> $OUT/logs/convert.log
  print -r -- "$num"$'\t'"$stem"$'\t'"$title"$'\t'"$coding"$'\t'"$(zstat +size $flow)"$'\t'"$(zstat +size $OUT/music/$stem.afb)" >> $OUT/music/tracks.tsv
done
rm -rf $OUT/work

( cd $OUT
  find music -type f | LC_ALL=C sort | while read -r f; do print -r -- "$(shasum -a 256 $f | cut -c1-64)  $f"; done
) > $OUT/outputs.sha256
EXPECTED=$RC/music-expected.sha256; (( FROM_ROM )) && EXPECTED=$RC/music-rom-expected.sha256
if (( ! ADPCM )) && [[ -z $GAIN ]] && [[ -f $EXPECTED ]]; then
  ok=0; bad=0; missing=0
  while read -r sum name; do
    [[ $sum == \#* || -z $sum ]] && continue
    got=$(grep -F "  $name" $OUT/outputs.sha256 | head -1 | cut -c1-64 || true)
    if [[ -z $got ]]; then (( missing += 1 )); print -r -- "   not built: $name"
    elif [[ $got == $sum ]]; then (( ok += 1 ))
    else (( bad += 1 )); print -r -- "   DIFFERS: $name"; fi
  done < $EXPECTED
  print -r -- "-- byte identity against recipes/${EXPECTED:t}: $ok identical, $bad different, $missing not built"
fi
printf -- '-- done in %.0f s: %s/music (%s bytes of AFB, %s of AFX)\n' $(( EPOCHREALTIME - START )) $OUT \
  "$(awk -F'\t' 'NR>1{s+=$6}END{print s}' $OUT/music/tracks.tsv)" "$(awk -F'\t' 'NR>1{s+=$5}END{print s}' $OUT/music/tracks.tsv)"
