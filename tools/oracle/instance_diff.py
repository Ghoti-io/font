#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Font.
#
# Ghoti.io Font is free software: you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""Static instances of variable fonts, this library against fontTools.

Every variable fixture and corpus font, each at several locations: the minimum,
the maximum and a point between on every axis. Both sides read the same 2.14 coordinates. A
font this library refuses is listed with its reason; a difference fails.
"""

import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import corpus
import oracle_env

ROOT = oracle_env.ROOT
DRIVER = os.path.join(ROOT, "build", "linux", "release", "apps", "examples",
                      "font-instance")
REFERENCE = os.path.join(ROOT, "tools", "oracle", "fonttools_instance.py")
FIXTURES = os.path.join(ROOT, "tests", "data", "fonts")
OUT = os.path.join(ROOT, "build", "oracle-instance")

# User-space values for the common axes; an axis a font lacks is ignored, and
# one it has is clamped by both sides to its range.
LOCATIONS = [
    {},
    {"wght": 1000, "wdth": 1000, "opsz": 1000, "slnt": 1000},
    {"wght": 1, "wdth": 1, "opsz": 1, "slnt": -1000},
    {"wght": 575, "wdth": 83.5, "opsz": 19, "slnt": -5},
]


def variable(path):
    with open(path, "rb") as handle:
        head = handle.read(12)
        if len(head) < 12 or head[:4] not in (b"\0\1\0\0", b"OTTO", b"true"):
            return False
        count = int.from_bytes(head[4:6], "big")
        tags = {handle.read(16)[:4] for _ in range(count)}
    return b"fvar" in tags


def main(argv):
    quiet = "--quiet" in argv
    paths = [os.path.join(FIXTURES, n) for n in sorted(os.listdir(FIXTURES))
             if n.endswith((".ttf", ".otf"))]
    paths += corpus.fonts("sfnt")
    paths = [p for p in paths if variable(p)]
    os.makedirs(OUT, exist_ok=True)
    listing = os.path.join(OUT, "jobs.json")

    def reference(mode, jobs):
        with open(listing, "w") as handle:
            json.dump(jobs, handle)
        command = oracle_env.command("fonttools", ["python3", REFERENCE, mode, listing])
        out = subprocess.run(command, capture_output=True, text=True, check=True).stdout
        return [json.loads(line) for line in out.splitlines() if line.startswith("{")]

    wanted = [{"font": path, "location": location, "ours": os.path.join(
        OUT, "%d-%d.bin" % (index, which))}
        for index, path in enumerate(paths) for which, location in enumerate(LOCATIONS)]
    jobs, refused = [], {}
    for job, located in zip(wanted, reference("locate", wanted)):
        if "error" in located:
            print("LOCATE %s: %s" % (job["font"], located["error"]))
            return 1
        job.update(located)
        run = subprocess.run([DRIVER, job["ours"], job["font"], "--coords"]
                             + [str(c) for c in job["coords"]],
                             capture_output=True, text=True)
        if run.returncode == 0:
            jobs.append(job)
        elif run.returncode == 1:
            refused[job["font"]] = run.stderr.strip().partition(": ")[2]
        else:
            print("crash %d: %s %s" % (run.returncode, job["font"], job["location"]))
            return 1
    answers = reference("compare", jobs)
    by_output = {j["ours"]: j for j in jobs}
    failed = 0
    for answer in answers:
        if answer.get("count") or "error" in answer:
            failed += 1
            job = by_output[answer["ours"]]
            print("DIFF %s %s: %s" % (job["font"], job["location"],
                                      answer.get("error") or
                                      "%d, %s" % (answer["count"], answer["wrong"])))
    for path, why in sorted(refused.items()):
        if not quiet:
            print("refused %s: %s" % (os.path.basename(path), why))
    print("instance: %d fonts, %d instances compared, %d differ, %d fonts refused"
          % (len(paths), len(answers), failed, len(refused)))
    return 1 if failed or len(answers) != len(jobs) or not jobs else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
