"""Summarises bench/race_depth.sh output: per depth, each build's median ns/msg, and each
build's change against the first build, round by round.

    python3 bench/race_summary.py race.txt

The first build named on the race's command line is the baseline. A change that wins most
rounds is worth more than its median, since the noise between rounds can be larger than the
change itself.
"""

import collections
import re
import statistics
import sys


def main(path):
    runs = collections.defaultdict(list)  # (depth, build, round) -> ns per message
    types = collections.defaultdict(list)  # (depth, build, type) -> timed ns
    builds = []
    for line in open(path):
        fields = dict(re.findall(r"(\w+)=(\S+)", line))
        if "build" not in fields:
            continue
        build, depth = fields["build"], int(fields["depth"])
        if build not in builds:
            builds.append(build)
        if "ns_per_msg" in fields:
            runs[(depth, build, int(fields["round"]))].append(
                float(fields["ns_per_msg"])
            )
        elif "type" in fields:
            types[(depth, build, fields["type"])].append(float(fields["timed_ns"]))

    base = builds[0]
    for depth in sorted({d for d, _, _ in runs}):
        rounds = sorted({r for d, _, r in runs if d == depth})
        print(f"depth {depth}")
        for build in builds:
            values = [v for r in rounds for v in runs.get((depth, build, r), [])]
            if not values:
                continue
            line = f"  {build}: median {statistics.median(values):.2f} ns/msg"
            if build != base:
                changes = [
                    statistics.median(runs[(depth, build, r)])
                    / statistics.median(runs[(depth, base, r)])
                    - 1
                    for r in rounds
                    if runs.get((depth, build, r)) and runs.get((depth, base, r))
                ]
                faster = sum(c < 0 for c in changes)
                line += (
                    f", {statistics.median(changes) * 100:+.1f}% against the baseline,"
                    f" faster in {faster} of {len(changes)} rounds"
                )
            print(line)
            per_type = [
                f"{t} {statistics.median(types[(depth, build, t)]):.1f}"
                for t in ("rest", "cancel", "modify", "take")
                if types.get((depth, build, t))
            ]
            print("    per type, ns: " + ", ".join(per_type))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: race_summary.py <race output>")
    main(sys.argv[1])
