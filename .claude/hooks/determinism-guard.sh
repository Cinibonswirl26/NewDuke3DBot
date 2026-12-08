#!/usr/bin/env bash
# PreToolUse (Edit|Write|MultiEdit): block edits that put lockstep hazards into
# bot decision code (CLAUDE.md, "Determinism: the rule that matters most").
# Checks only the text being written, with comments and string literals
# stripped. bot_debug.* is observation-only code and is not checked.
set -u

python3 -I -c '
import json, re, sys

d = json.load(sys.stdin)
ti = d.get("tool_input") or {}
f = ti.get("file_path") or ""
if not re.search(r"/source/netduke32/src/(bot_(nav|path|sim|combat)|dukebot)\.(cpp|h)$", f):
    sys.exit(0)

texts = [ti.get("new_string") or "", ti.get("content") or ""]
texts += [e.get("new_string") or "" for e in (ti.get("edits") or [])]
text = "\n".join(texts)
text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)   # block comments
text = re.sub(r"//[^\n]*", " ", text)                 # line comments
text = re.sub(r"\"(\\.|[^\"\\\n])*\"", "\"\"", text)  # string literals

banned = [
    (r"(?<![\w])krand\s*\(", "krand() (use seed_krand(&bot->rand))"),
    (r"(?<![\w])rand\s*\(", "rand() (use seed_krand(&bot->rand))"),
    (r"g_globalRandom", "g_globalRandom (use seed_krand(&bot->rand))"),
    (r"(?<![\w])(float|double)(?![\w])", "float/double (integer math only)"),
    (r"totalclock", "totalclock (use gameTick)"),
    (r"myconnectindex", "myconnectindex (differs between peers)"),
    (r"screenpeek", "screenpeek (differs between peers)"),
]
hits = [why for pat, why in banned if re.search(pat, text)]
if hits:
    sys.stderr.write("Determinism guard: this edit to %s would use %s. Bot decision code runs in the lockstep "
                     "game tick on every peer (CLAUDE.md, Determinism). Debug-only code belongs in bot_debug.cpp.\n"
                     % (f.rsplit("/", 1)[-1], "; ".join(hits)))
    sys.exit(2)
'
