#!/bin/zsh
# Alternating depth runs: rounds x depths x layouts, rotating the layout order each round.
# Needs build/flat, build/split and build/split_side (see results/README.md). Paths are from
# the repo root. Empties <output> first, then appends a line per repetition, each prefixed
# with round=, and prints the time and load average after each round.
#
#   ./run_depth.sh <rounds> <repetitions> <output> <depth>...
#
# The two recorded runs:
#   ./run_depth.sh 4 5 results/depth.txt 10000 100000 300000 600000 1000000 1500000 3000000
#   ./run_depth.sh 8 3 results/depth2.txt 300000 600000 1000000 1500000 3000000 > results/depth2.progress
cd "$(dirname "$0")"
if (( $# < 4 )); then
  echo "usage: $0 <rounds> <repetitions> <output> <depth>..." >&2
  exit 2
fi
rounds=$1; reps=$2; out=$3
shift 3
mkdir -p "$(dirname "$out")"; : > "$out"
orders=("flat split split_side" "split split_side flat" "split_side flat split")
for (( round = 1; round <= rounds; ++round )); do
  for d in "$@"; do
    for L in ${=orders[$(( (round - 1) % 3 + 1 ))]}; do
      build/$L/lob_depth_bench $d $reps | sed "s/^/round=$round /" >> "$out"
    done
  done
  echo "round $round done $(date +%H:%M:%S) load $(uptime | sed 's/.*averages: //')"
done
