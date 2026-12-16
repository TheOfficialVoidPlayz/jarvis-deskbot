#!/usr/bin/env python3
# Writes persona.h from persona.txt. Not secret.
# Upstream ships persona.h with the comment "Generated from persona.txt" and no script;
# this reproduces that layout (one C string literal per line, \n on every line but the last).
import os

d = os.path.dirname(os.path.abspath(__file__))
text = open(os.path.join(d, "persona.txt"), encoding="utf-8").read()
if text.endswith("\n"):
    text = text[:-1]
lines = text.split("\n")

def esc(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')

parts = [
    "// Generated from persona.txt by gen_persona.py (Jarvis voice persona). Not secret.\n",
    "// Modified for the Jarvis Deskbot fork: spoken instructions are the Jarvis persona.\n",
    "#pragma once\n",
    "static const char JARVIS_INSTRUCTIONS[] =\n",
]
for i, line in enumerate(lines):
    nl = "" if i == len(lines) - 1 else "\\n"
    end = ";" if i == len(lines) - 1 else ""
    parts.append('"%s%s"%s\n' % (esc(line), nl, end))
open(os.path.join(d, "persona.h"), "w", encoding="utf-8").write("".join(parts))
print("persona.h written (%d lines)" % len(lines))
