#!/bin/zsh
cd "$(dirname "$0")"
mkdir -p results; out=results/depth.txt; : > $out
orders=("flat split split_side" "split split_side flat" "split_side flat split")
for round in 1 2 3 4; do
  for d in 10000 100000 300000 600000 1000000 1500000 3000000; do
    for L in ${=orders[$(( (round - 1) % 3 + 1 ))]}; do
      build/$L/lob_depth_bench $d 5 | sed "s/^/round=$round /" >> $out
    done
  done
  echo "round $round done"
done
