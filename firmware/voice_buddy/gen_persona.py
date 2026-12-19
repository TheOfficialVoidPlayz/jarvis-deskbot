#!/usr/bin/env python3
# Writes persona.h from persona.txt. Not secret.
# Upstream ships persona.h with the comment "Generated from persona.txt" and no script;
# this reproduces that layout (one C string literal per line, \n on every line but the last).
import os

d = os.path.dirname(os.path.abspath(__file__))

def esc(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')

def literals(text):
    if text.endswith("\n"):
        text = text[:-1]
    lines = text.split("\n")
    out = []
    for i, line in enumerate(lines):
        nl = "" if i == len(lines) - 1 else "\\n"
        end = ";" if i == len(lines) - 1 else ""
        out.append('"%s%s"%s\n' % (esc(line), nl, end))
    return out, len(lines)

def load(name):
    path = os.path.join(d, name)
    text = open(path, encoding="utf-8").read() if os.path.exists(path) else ""
    if text and not text.startswith("\n"):
        text = "\n" + text
    return text

base = open(os.path.join(d, "persona.txt"), encoding="utf-8").read()
# Addenda are appended at session start: one of them, never both.
noservo = load("persona_noservo.txt")
servo = load("persona_servo.txt")

def emit(name, text, parts):
    lits, n = literals(text)
    if not lits:
        return 0
    parts.append("static const char %s[] =\n" % name)
    parts.extend(lits)
    return n

parts = [
    "// Generated from persona.txt, persona_noservo.txt, and persona_servo.txt by gen_persona.py. Not secret.\n",
    "// Modified for the Jarvis Deskbot fork: spoken instructions are the Jarvis persona.\n",
    "// The voice session appends exactly one addendum: noservo, or servo when a PCA9685 answered.\n",
    "#pragma once\n",
]
nbase = emit("JARVIS_INSTRUCTIONS", base, parts)
nnone = emit("JARVIS_NOSERVO_INSTRUCTIONS", noservo, parts)
nservo = emit("JARVIS_SERVO_INSTRUCTIONS", servo, parts)
open(os.path.join(d, "persona.h"), "w", encoding="utf-8").write("".join(parts))
print("persona.h written (%d base, %d noservo, %d servo lines)" % (nbase, nnone, nservo))
