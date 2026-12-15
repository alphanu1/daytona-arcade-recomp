#!/bin/bash
# usage: errsum.sh LOGFILE [MAXLINES]  -> compact, de-duplicated list of every error
grep -E 'error:|FAILED:|undefined symbol|fatal error' "$1" \
  | sed -E 's#/home/runner/work/[^/]+/[^/]+/##g' | sort -u | cut -c1-230 | head -"${2:-70}"
echo "(total error lines: $(grep -cE 'error:' "$1"))"
