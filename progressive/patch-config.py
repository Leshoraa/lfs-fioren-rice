#!/usr/bin/env python3
"""Idempotent patcher for /etc/progressive/config.py matching Fioren's LFS setup."""
import sys

path = sys.argv[1]
s = open(path, "r", encoding="utf-8").read()

repls = [
    ('    rootimage = ""', '    rootimage = "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg"'),
    ('["MODKEY", "Return", "spawn", "foot"]', '["MODKEY", "Return", "spawn", "underterm"]'),
    ('["MODKEY", "t", "spawn", "foot"]', '["MODKEY", "t", "spawn", "underterm"]'),
    ('["MODKEY", "d", "spawn", "wmenu-run"]', '["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"]'),
    ('["MODKEY", "d", "spawn", "mew-run"]', '["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"]'),
]

changed = 0
for old, new in repls:
    if new in s:
        continue
    if old in s:
        s = s.replace(old, new, 1)
        changed += 1

if 'autostart = [' in s and '"fioren-bar"' not in s:
    import re
    s2, n = re.subn(
        r'autostart\s*=\s*\[[^\]]*\]',
        'autostart = [\n    "fioren-bar",\n]',
        s,
        count=1,
    )
    if n:
        s = s2
        changed += 1
elif 'autostart =' not in s:
    s += '\nautostart = [\n    "fioren-bar",\n]\n'
    changed += 1

open(path, "w", encoding="utf-8").write(s)
print(f"patch-config.py: {changed} perubahan diterapkan ke {path}")
