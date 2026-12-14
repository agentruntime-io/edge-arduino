#!/usr/bin/env bash
# Sum the pre-merge string section sizes (.rodata.*.str1.*) of objects: objstrings.sh <objdump> <obj>...
OD="$1"; shift
for o in "$@"; do
  "$OD" -h "$o" | awk -v f="$(basename "$o")" '$2 ~ /\.str1\./ {s += strtonum("0x"$3)} END {printf "%8d %s\n", s, f}'
done
