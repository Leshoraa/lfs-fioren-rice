#!/usr/bin/env python3
"""Idempotent patcher for an existing /etc/progressive/config.py."""
import re
import sys

path = sys.argv[1]
s = open(path, "r", encoding="utf-8").read()

WALL_HELPER = (
    'def _fioren_initial_wall():\n'
    '    import os\n'
    '    try:\n'
    '        with open("/etc/fioren-wallpaper", "r", encoding="utf-8") as f:\n'
    '            p = os.path.expanduser(f.readline().strip())\n'
    '        if p and os.path.isfile(p):\n'
    '            return p\n'
    '    except OSError:\n'
    '        pass\n'
    '    return "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg"\n'
    '\n'
    '\n'
)

OLD_WALL_HELPER = (
    'def _fioren_initial_wall():\n'
    '    try:\n'
    '        with open("/etc/fioren-wallpaper", "r", encoding="utf-8") as f:\n'
    '            p = f.readline().strip()\n'
    '        if p:\n'
    '            with open(p, "rb"):\n'
    '                return p\n'
    '    except Exception:\n'
    '        pass\n'
    '    return "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg"\n'
    '\n'
    '\n'
)

changed = 0
if OLD_WALL_HELPER in s:
    s = s.replace(OLD_WALL_HELPER, WALL_HELPER, 1)
    changed += 1
elif 'def _fioren_initial_wall():' not in s and 'class Appearance:' in s:
    s = s.replace('class Appearance:', WALL_HELPER + 'class Appearance:', 1)
    changed += 1

repls = [
    ('    rootimage = ""', '    rootimage = _fioren_initial_wall()'),
    ('    rootimage = "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg"', '    rootimage = _fioren_initial_wall()'),
    ('["MODKEY", "Return", "spawn", "foot"]', '["MODKEY", "Return", "spawn", "underterm"]'),
    ('["MODKEY", "t", "spawn", "foot"]', '["MODKEY", "t", "spawn", "underterm"]'),
    ('["MODKEY", "d", "spawn", "wmenu-run"]', '["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"]'),
    ('["MODKEY", "d", "spawn", "mew-run"]', '["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"]'),
    ('    zoom_step = 1.15', '    zoom_step = 1.09'),
    ('    borderpx = 0', '    borderpx = 8'),
    ('    borderpx = 6', '    borderpx = 8'),
    ('    borderspx = 3', '    borderspx = 4'),
    ('    borderspx = 2', '    borderspx = 4'),
    ('    borderepx = 4', '    borderepx = 2'),
    ('    borderspx_offset = 2', '    borderspx_offset = 4'),
    ('    borderspx_offset = 0', '    borderspx_offset = 4'),
    ('    borderepx_negative_offset = 0', '    borderepx_negative_offset = 6'),
    ('    bordercolor = "0xafa9a5ff"', '    bordercolor = "0x00000000"'),
    ('    focuscolor = "0xafa9a5ff"', '    focuscolor = "0x00000000"'),
    ('    scenefx_corner_radius = 12', '    scenefx_corner_radius = 0'),
    ('    scenefx_opacity_inactive = 0.96', '    scenefx_opacity_inactive = 1.0'),
    ('    blur = True', '    blur = False'),
    ('    blur_num_passes = 3', '    blur_num_passes = 2'),
    ('    starfield = True                #', '    starfield = False               #'),
    ('["NONE", "Print", "spawn", "fioren-shot area"]', '["NONE", "Print", "spawn", "fioren-shot full"]'),
]

for old, new in repls:
    if new in s:
        continue
    if old in s:
        s = s.replace(old, new, 1)
        changed += 1

for pat in (
    r'^[ \t]*\["MODKEY\|SHIFT",[ \t]*"s",[ \t]*"togglemode",[ \t]*None\],.*\n',
    r'^[ \t]*\["MODKEY\|CTRL",[ \t]*"s",[ \t]*"flydown",[ \t]*None\],.*\n',
    r'^[ \t]*\["MODKEY",[ \t]*"c",[ \t]*"cameracenter",[ \t]*None\],.*\n',
    r'^[ \t]*\["MODKEY",[ \t]*"b",[ \t]*"spawn",[ \t]*"firefox"\],.*\n',
):
    s2, n = re.subn(pat, "", s, flags=re.MULTILINE)
    if n:
        s = s2
        changed += n

anchor = '    ["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"],\n'
if anchor in s:
    ins_at = anchor
    for key, line in [
        ('["MODKEY", "e", "spawn",', '    ["MODKEY", "e", "spawn", "sh -c \'if [ -x \\"$HOME/.local/bin/pcmanfm-qt\\" ]; then exec \\"$HOME/.local/bin/pcmanfm-qt\\"; fi; exec pcmanfm-qt\'"],\n'),
        ('    ["MODKEY", "b", "spawn",', '    ["MODKEY", "b", "spawn", "sh -c \'if [ -x \\"$HOME/.local/bin/falkon\\" ]; then exec \\"$HOME/.local/bin/falkon\\"; fi; exec falkon\'"],\n'),
        ('["MODKEY", "c", "spawn",', '    ["MODKEY", "c", "spawn", "sh -c \'if [ -x \\"$HOME/.local/bin/codium\\" ]; then exec \\"$HOME/.local/bin/codium\\"; fi; f=\\"\\"; [ -e /proc/self/ns/user ] || f=\\"--no-sandbox\\"; exec codium --ozone-platform-hint=auto $f\'"],\n'),
        ('["MODKEY|ALT", "c", "orbitcenter", None]', '    ["MODKEY|ALT", "c", "orbitcenter", None],\n'),
        ("RTMIN+1", '    ["MODKEY|ALT", "w", "spawn", "pkill -RTMIN+1 -x fioren-bar"],\n'),
        ("RTMIN+2", '    ["MODKEY", "v", "spawn", "pkill -RTMIN+2 -x fioren-bar"],\n'),
        ("RTMIN+3", '    ["MODKEY", "n", "spawn", "pkill -RTMIN+3 -x fioren-bar"],\n'),
        ("RTMIN+4", '    ["ALT", "p", "spawn", "pkill -RTMIN+4 -x fioren-bar"],\n'),
        ("XF86PowerOff", '    ["NONE", "XF86PowerOff", "spawn", "pkill -RTMIN+7 -x fioren-bar"],\n'),
        ('["MODKEY|SHIFT", "s", "spawn", "fioren-shot area"]', '    ["MODKEY|SHIFT", "s", "spawn", "fioren-shot area"],\n'),
        ('["MODKEY|CTRL", "s", "spawn", "fioren-shot timer5"]', '    ["MODKEY|CTRL", "s", "spawn", "fioren-shot timer5"],\n'),
        ('["NONE", "Print", "spawn", "fioren-shot full"]', '    ["NONE", "Print", "spawn", "fioren-shot full"],\n'),
        ('["MODKEY", "r", "spawn", "fioren-rec toggle"]', '    ["MODKEY", "r", "spawn", "fioren-rec toggle"],\n'),
        ('XF86MonBrightnessUp', '    ["NONE", "XF86MonBrightnessUp", "spawn", "/usr/local/bin/brightness up"],\n'),
        ('XF86MonBrightnessDown', '    ["NONE", "XF86MonBrightnessDown", "spawn", "/usr/local/bin/brightness down"],\n'),
        ('XF86AudioRaiseVolume', '    ["NONE", "XF86AudioRaiseVolume", "spawn", "/usr/local/bin/volume up"],\n'),
        ('XF86AudioLowerVolume', '    ["NONE", "XF86AudioLowerVolume", "spawn", "/usr/local/bin/volume down"],\n'),
        ('XF86AudioMute', '    ["NONE", "XF86AudioMute", "spawn", "/usr/local/bin/volume mute"],\n'),
        ('XF86AudioMicMute', '    ["NONE", "XF86AudioMicMute", "spawn", "/usr/local/bin/volume micmute"],\n'),
        ('XF86KbdBrightnessUp', '    ["NONE", "XF86KbdBrightnessUp", "spawn", "/usr/local/bin/fioren-hwctl kbd up"],\n'),
        ('XF86KbdBrightnessDown', '    ["NONE", "XF86KbdBrightnessDown", "spawn", "/usr/local/bin/fioren-hwctl kbd down"],\n'),
        ('XF86KbdLightOnOff', '    ["NONE", "XF86KbdLightOnOff", "spawn", "/usr/local/bin/fioren-hwctl kbd cycle"],\n'),
        ('["NONE", "XF86TouchpadToggle"', '    ["NONE", "XF86TouchpadToggle", "toggletouchpad", None],\n'),
        ('["SUPER|CTRL", "XF86TouchpadToggle"', '    ["SUPER|CTRL", "XF86TouchpadToggle", "toggletouchpad", None],\n'),
        ('XF86TouchpadOn', '    ["NONE", "XF86TouchpadOn", "touchpad", "on"],\n'),
        ('XF86TouchpadOff', '    ["NONE", "XF86TouchpadOff", "touchpad", "off"],\n'),
        ('["MODKEY|SHIFT", "t", "toggletouch", None]', '    ["MODKEY|SHIFT", "t", "toggletouch", None],\n'),
        ('["MODKEY|ALT", "n", "spawn", "/usr/local/bin/fioren-hwctl numpad toggle"]', '    ["MODKEY|ALT", "n", "spawn", "/usr/local/bin/fioren-hwctl numpad toggle"],\n'),
    ]:
        if key not in s:
            s = s.replace(ins_at, ins_at + line, 1)
            changed += 1
        if line in s:
            ins_at = line

if '["MODKEY", "f", "togglefullscreen", None],\n' in s and 'togglefill' not in s:
    s = s.replace(
        '    ["MODKEY", "f", "togglefullscreen", None],\n',
        '    ["MODKEY", "f", "togglefullscreen", None],\n'
        '    ["MODKEY|SHIFT", "f", "togglefill", None],\n',
        1,
    )
    changed += 1

if 'autostart = [' in s and '"fioren-bar"' not in s:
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
print(f"patch-config.py: {changed} changes applied to {path}")
