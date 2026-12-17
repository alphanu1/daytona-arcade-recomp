#!/bin/bash
# usage: errsum.sh LOGFILE [MAXLINES]  -> compact, de-duplicated list of every error (compiler AND linker)
grep -E 'error:|FAILED:|fatal error|^ld:|Undefined symbols|symbol\(s\) not found|referenced from|library not found|framework not found|duplicate symbol|not a Mach-O|unsupported' "$1" \
  | sed -E 's#/home/runner/work/[^/]+/[^/]+/##g' | sort -u | cut -c1-230 | head -"${2:-70}"
echo "(total error lines: $(grep -cE 'error:|^ld:' "$1"))"
