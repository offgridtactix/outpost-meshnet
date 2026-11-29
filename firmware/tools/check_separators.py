#!/usr/bin/env python3
"""
Separator guard (0.9.6): OVL1 profile bodies are ';'-separated k=v pairs.
Profile pair-walks must NEVER split on ',' — commas belong to other
sub-formats only (FRNDSET id lists, PROFCFG aud=/med= fields, waypoint
lat,lon pairs). The ',' bug shipped twice (stripMedical in the module,
profPair in the deck UI) because nothing checked for it; this script
extracts the named profile pair-walk functions and fails if a comma
char-literal appears in their code (comments stripped first).

Run by firmware/setup.sh against the canonical sources; exit 1 = bug.
"""
import os
import re
import sys

# (file, function-name marker) — the body is taken from the marker line
# to the closing brace at column 0.
CHECKS = [
    ("src/OverlandModule.cpp", "OverlandModule::stripMedical"),
    ("src/OverlandModule.cpp", "OverlandModule::profSubjectOf"),
    ("src/graphics/OutpostUI.cpp", "bool profPair("),
]


def function_body(text, marker):
    i = text.find(marker)
    if i < 0:
        return None
    j = text.find("\n}\n", i)
    if j < 0:
        return None
    return text[i:j]


def strip_comments(code):
    code = re.sub(r"/\*.*?\*/", "", code, flags=re.S)
    code = re.sub(r"//[^\n]*", "", code)
    return code


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    bad = 0
    for rel, marker in CHECKS:
        path = os.path.join(root, rel)
        body = function_body(open(path).read(), marker)
        if body is None:
            print("separator guard: function not found: %s in %s" % (marker, rel))
            bad += 1
            continue
        if re.search(r"','", strip_comments(body)):
            print("separator guard: FAIL — %s in %s splits on ','" % (marker, rel))
            bad += 1
        else:
            print("separator guard: ok — %s (%s)" % (marker, rel))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
