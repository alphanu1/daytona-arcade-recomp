#!/usr/bin/env zsh
# The original's sound effects and voices as AICAflow assets: one AFB sample bank and one .dsx (index, engine tables,
# control flows) per bank of sfx-banks.txt: the race bank (resident) and one phrase pack per music track tNN (loaded
# with the track, code/audio/sound.c).
#
#   zsh platform/dreamcast-native/recipes/build_sfx.sh ROMSET.zip OUTDIR [--aicaflow DIR] [--music DIR] [--music-adpcm DIR]
#
# ROMSET.zip  the daytona93 set (MAME layout) with its sound ROMs: epr-16720/16721 (the 68000 program, Revision A's,
#             as MAME's set has it) and mpr-16491..16494 (the MultiPCM samples), checked by CRC.
# OUTDIR      output directory (keep it under the ignored build/); OUTDIR/sfx is made from scratch on every run.
# --aicaflow DIR  AICAflow checkout with AICAforge (default: extern/aicaflow from platform/dreamcast-native/scripts/fetch_aicaflow.sh).
# --music DIR the music/ of build_music.sh: the race bank must fit next to its race recording t03 (a song since
#             recipes/music.afbm); without it the check uses t03's PCM8 size as a flow (1,561,766 bytes with its flow).
#             Each phrase pack tNN must fit beside the race bank and its track tNN (PCM8, or else the ADPCM copy of
#             --music-adpcm DIR, build_assets.sh's music_adpcm, as code/audio/sound.c chooses); without --music the
#             packs are not checked.
#
# Needs: platform/dreamcast-native/scripts/fetch_aicaflow.sh run once, a C11 and a C++20 compiler, zlib headers (AICAforge), python3.
#
# Steps: tools/extract_sound_roms.py (sound images, deleted at the end), tools/prepare_sfx.cpp render (the native
# sequencer plays every effect command from the boot state into a MultiPCM VGM; engine layers and their tables),
# AICAforge afx_vgm on the flows a bank lists (PCM8 or ADPCM), prepare_sfx park on the engine layers (controlled
# flows), afx_bank --merge per bank, prepare_sfx pack.
#
# Outputs (ROM-derived: never commit them):
#   OUTDIR/sfx/BANK.afb   the bank's samples
#   OUTDIR/sfx/BANK.dsx   its index, velocity gains, engine table and flows (code/audio/sfx.c)
#   OUTDIR/sfx/render.tsv every flow rendered (key, command, kind, track, notes, voices, length, samples)
#   OUTDIR/sfx/banks.tsv  per bank: flows, AFB bytes, AICA bytes (32-byte allocations), what is left in AICA RAM
#                         (the race bank beside t03; a pack beside the race bank and its track), and that track
#   OUTDIR/outputs.sha256 sha256 of every file in sfx/; compared with recipes/sfx-expected.sha256 when it exists
emulate -L zsh
setopt err_exit pipe_fail no_unset
zmodload zsh/datetime
zmodload -F zsh/stat b:zstat

SELF=${0:A}
RC=${SELF:h}
REPO=${RC:h:h:h}
DN=$REPO/platform/dreamcast-native
# AICAflow's asset arena on hardware ("Sound: AICAflow up, ... bytes"); the race recording t03 with its flow (PCM8).
ARENA=2072768
RACE_MUSIC_DEFAULT=1561766

usage() { sed -n '2,32p' $SELF | sed 's/^# \{0,1\}//'; exit 2; }
(( $# >= 2 )) || usage
ROMSET=${1:A}; OUT=${2:A}; shift 2
AF=$REPO/extern/aicaflow; MUSIC=""; MUSIC_ADPCM=""
while (( $# )); do
  case $1 in
    --aicaflow) AF=${2:A}; shift;;
    --music) MUSIC=${2:A}; shift;;
    --music-adpcm) MUSIC_ADPCM=${2:A}; shift;;
    *) usage;;
  esac
  shift
done
[[ -f $ROMSET ]] || { print -u2 -r -- "ROM set $ROMSET not found"; exit 2; }
[[ -f $AF/dependencies/AICAforge/Makefile ]] || { print -u2 -r -- "no AICAflow/AICAforge at $AF: run platform/dreamcast-native/scripts/fetch_aicaflow.sh"; exit 2; }

START=$EPOCHREALTIME
W=$OUT/work/sfx
rm -rf $W $OUT/sfx
mkdir -p $OUT/logs $W/bin $OUT/sfx
print -r -- "-- AICAforge tools ($AF) and prepare_sfx"
{ make -C $AF authoring
  cc -std=c11 -O2 -c -I$AF/driver/format/include $AF/driver/format/src/codec.c -o $W/bin/codec.o
  c++ -std=c++20 -O2 -DM2_DC_NATIVE_HOST -I$REPO/src -I$AF/driver/format/include $DN/tools/prepare_sfx.cpp \
      $REPO/src/runtime/native_sound_sequencer.cpp $W/bin/codec.o -o $W/bin/prepare_sfx
} > $OUT/logs/sfx-tools.log 2>&1 || { tail -20 $OUT/logs/sfx-tools.log; exit 1; }
VGM=$AF/dependencies/AICAforge/build/afx_vgm
BANK=$AF/dependencies/AICAforge/build/afx_bank
P=$W/bin/prepare_sfx

print -r -- "-- sound images and the render"
python3 -I $DN/tools/extract_sound_roms.py $ROMSET $W/sound
$P render $W/sound $W/render
rm -rf $W/sound
cp $W/render/render.tsv $OUT/sfx/

# Banks: "BANK CODING KEY..." lines; a range FIRST-LAST covers the rendered keys with FIRST's prefix in between.
typeset -A coding
banks=()
while read -r bank code keys; do
  [[ -z $bank || $bank == \#* ]] && continue
  [[ $code == (pcm8|adpcm) ]] || { print -u2 -r -- "sfx-banks.txt: coding $code"; exit 1; }
  (( ${banks[(Ie)$bank]} )) || banks+=($bank)
  expanded=$(python3 -I - $W/render/render.tsv ${=keys} <<'EOF'
import sys
keys = [line.split('\t')[0] for line in open(sys.argv[1]).read().splitlines()[1:]]
for spec in sys.argv[2:]:
    if '-' in spec:
        first, last = spec.split('-')
        n = 0
        while n < min(len(first), len(last)) and first[n] == last[n]:
            n += 1
        prefix, lo, hi = first[:n], int(first[n:], 16), int(last[n:], 16)
        found = [k for k in keys if k.startswith(prefix) and len(k) == len(first) and lo <= int(k[n:], 16) <= hi]
    else:
        found = [k for k in keys if k == spec]
        if not found:
            sys.exit(f'sfx-banks.txt: {spec} was not rendered (it sounds nothing)')
    print('\n'.join(found))
EOF
  )
  for key in ${(f)expanded}; do
    [[ -n $key ]] || continue
    [[ -z ${coding[$bank/$key]:-} ]] || { print -u2 -r -- "sfx-banks.txt: $key twice in $bank"; exit 1; }
    coding[$bank/$key]=$code
  done
done < $RC/sfx-banks.txt

# A track's AICA RAM in DIR (nothing printed: not there): its bank's payload, and its flow, or its song plus the
# song's runtime block, AFX_SONG_RUNTIME_BYTES(0) = 288 bytes (code/audio/sound.c). A plain flow (tNN.afx) has none.
music_bytes() {
  local dir=$1 track=$2
  [[ -n $dir && -f $dir/$track.afb ]] || return 0
  if [[ -f $dir/$track.afm ]]; then print -r -- $(( $(zstat +size $dir/$track.afb) - 32 + $(zstat +size $dir/$track.afm) + 288 ))
  elif [[ -f $dir/$track.afx ]]; then print -r -- $(( $(zstat +size $dir/$track.afb) - 32 + $(zstat +size $dir/$track.afx) )); fi
}
race_music=$RACE_MUSIC_DEFAULT
if [[ -n $MUSIC ]]; then
  race_music=$(music_bytes $MUSIC t03)
  [[ -n $race_music ]] || { print -u2 -r -- "no t03.afb with t03.afm or t03.afx in $MUSIC"; exit 2; }
fi
race_aica=0
print -r -- $'bank\tflows\tafb_bytes\taica_bytes\tleft\tbeside' > $OUT/sfx/banks.tsv
for bank in $banks; do
  print -r -- "-- bank $bank"
  mkdir -p $W/raw/$bank $W/merged/$bank
  n=0
  for entry in ${(ok)coding}; do
    [[ ${entry%%/*} == $bank ]] || continue
    key=${entry#*/}; opts=(); [[ ${coding[$entry]} == adpcm ]] && opts=(--adpcm)
    $VGM $W/render/vgm/$key.vgm $W/raw/$bank/$key.afx $opts >> $OUT/logs/sfx-convert.log
    rm -f $W/raw/$bank/$key.afc $W/raw/$bank/$key.afv
    if [[ $key == e<0-9> ]]; then
      $P park $W/raw/$bank/$key.afx $W/raw/$bank/$key.parked
      mv $W/raw/$bank/$key.parked $W/raw/$bank/$key.afx
    fi
    (( n += 1 ))
  done
  $BANK --merge $OUT/sfx/$bank.afb $W/merged/$bank $W/raw/$bank/*.afx >> $OUT/logs/sfx-convert.log
  $P pack $W/render/render.tsv $W/render/engine.tbl $W/render/gains.bin $W/merged/$bank $OUT/sfx/$bank.dsx
  aica=$(python3 -I - $OUT/sfx/$bank.afb $OUT/sfx/$bank.dsx <<'EOF'
import struct, sys
align = lambda n: (n + 31) & ~31
afb = open(sys.argv[1], 'rb').read()
dsx = open(sys.argv[2], 'rb').read()
total = align(struct.unpack_from('<I', afb, 20)[0])
count, directory = struct.unpack_from('<II', dsx, 8)
for i in range(count):
    offset = struct.unpack_from('<I', dsx, directory + 16 * i + 8)[0]
    total += align(struct.unpack_from('<I', dsx, offset + 20)[0])  # the AFX upload image
print(total)
EOF
  )
  left=""; beside=""
  if [[ $bank == race ]]; then
    left=$(( ARENA - race_music - aica )); beside="t03 ($race_music)"; race_aica=$aica
    if (( left < 4096 )); then
      print -u2 -r -- "the race bank does not fit beside the race music: $left bytes left (less than 4 KiB)"; exit 1
    fi
  elif [[ $bank == t<01-45> && -n $MUSIC ]]; then
    # The track's phrase pack loads first; the track then takes PCM8 where that fits beside the race bank and the
    # pack, else its ADPCM copy (code/audio/sound.c LOAD_ROOM).
    (( race_aica )) || { print -u2 -r -- "sfx-banks.txt: the race bank comes before the phrase packs"; exit 1; }
    music=$(music_bytes $MUSIC $bank); beside="$bank PCM8 ($music)"
    [[ -n $music ]] || { print -u2 -r -- "phrase pack $bank: no track $bank in $MUSIC"; exit 1; }
    left=$(( ARENA - race_aica - aica - music ))
    if (( left < 4096 )); then
      music=$(music_bytes "$MUSIC_ADPCM" $bank); beside="$bank ADPCM ($music)"
      [[ -n $music ]] && left=$(( ARENA - race_aica - aica - music ))
      if [[ -z $music ]] || (( left < 4096 )); then
        print -u2 -r -- "phrase pack $bank does not fit beside the race bank and its track (PCM8, or ADPCM from --music-adpcm)"; exit 1
      fi
    fi
  fi
  print -r -- "$bank"$'\t'"$n"$'\t'"$(( $(zstat +size $OUT/sfx/$bank.afb) - 32 ))"$'\t'"$aica"$'\t'"$left"$'\t'"$beside" >> $OUT/sfx/banks.tsv
  print -r -- "   $bank: $n flows, $aica bytes of AICA RAM${left:+; $left left beside $beside}"
done

rm -rf $W

( cd $OUT
  find sfx -type f | LC_ALL=C sort | while read -r f; do print -r -- "$(shasum -a 256 $f | cut -c1-64)  $f"; done
) > $OUT/outputs.sha256
if [[ -f $RC/sfx-expected.sha256 ]]; then
  ok=0; bad=0; missing=0
  while read -r sum name; do
    [[ $sum == \#* || -z $sum ]] && continue
    got=$(grep -F "  $name" $OUT/outputs.sha256 | head -1 | cut -c1-64 || true)
    if [[ -z $got ]]; then (( missing += 1 )); print -r -- "   not built: $name"
    elif [[ $got == $sum ]]; then (( ok += 1 ))
    else (( bad += 1 )); print -r -- "   DIFFERS: $name"; fi
  done < $RC/sfx-expected.sha256
  print -r -- "-- byte identity against recipes/sfx-expected.sha256: $ok identical, $bad different, $missing not built"
fi
printf -- '-- done in %.0f s: %s/sfx\n' $(( EPOCHREALTIME - START )) $OUT
