#!/bin/bash
# Races builds of lob_depth_bench against each other. Each round runs every build once at each
# depth, and the build that goes first rotates from round to round, so drift during the race
# hits every build alike. Results go to stdout, one line per repetition, each prefixed with
# round= and build= (the folder as given); bench/race_summary.py reads them.
#
#   bench/race_depth.sh <rounds> "<depths>" <build folder>... > race.txt
#   bench/race_depth.sh 6 "10000 1000000" /tmp/old/build/release build/release > race.txt
#
# Close other apps first. Near the L2 size (300k to 600k orders), whatever else ran on the same
# cores changed a run by up to 2x
set -eu

if [ $# -lt 3 ]; then
  echo "usage: $0 <rounds> \"<depths>\" <build folder>..." >&2
  exit 2
fi
rounds=$1
depths=$2
shift 2
builds=("$@")
n=${#builds[@]}
for b in "${builds[@]}"; do
  if [ ! -x "$b/lob_depth_bench" ]; then
    echo "no lob_depth_bench in $b" >&2
    exit 2
  fi
done

for ((round = 1; round <= rounds; ++round)); do
  for depth in $depths; do
    for ((k = 0; k < n; ++k)); do
      b=${builds[$(((k + round - 1) % n))]}
      "$b/lob_depth_bench" "$depth" 3 | sed "s|^|round=$round build=$b |"
    done
  done
  echo "round $round of $rounds done, load $(sysctl -n vm.loadavg)" >&2
done
