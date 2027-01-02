# ---------------------------------------------------------------------------
# Progressive default configuration.
#
# Copy this file to ~/.config/progressive/config.py and edit it. Your file is
# executed on top of these defaults, so you may override single values:
#
#     Orbital.orbit_speed = 30
#     keys.append(["MODKEY", "b", "spawn", "falkon"])
#
# or replace whole tables with your own. The compositor reloads this file by itself
# whenever it is saved.
# ---------------------------------------------------------------------------

# Colors: "0xRRGGBBAA", "#RRGGBBAA", "#RRGGBB" or [r, g, b, a] floats (0..1).
# Durations are milliseconds. Animations are always enabled.


def _fioren_initial_wall():
    import os
    try:
        with open("/etc/fioren-wallpaper", "r", encoding="utf-8") as f:
            p = os.path.expanduser(f.readline().strip())
        if p and os.path.isfile(p):
            return p
    except OSError:
        pass
    return "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg"


class Appearance:
    sloppyfocus = True                    # focus follows the mouse
    bypass_surface_visibility = False     # keep idle inhibitors working when hidden
    rootcolor = "0x05060aff"              # the void behind everything (fades to a new value on reload)
    fullscreen_bg = "0x000000ff"
    rootimage = _fioren_initial_wall()                        # wallpaper, e.g. "~/Pictures/wall.jpg"; "" = none. An unreadable or
                                          # broken image is not applied. It fades in on reload as well.
    rootimage_zoom = 1.35                 # wallpaper magnification at zoom_max relative to zoom_min (1.0 = never zooms)
    rootimage_pan = 0.3                   # share of the camera movement the wallpaper follows (0 = fixed)
    rootimage_animations = True           # True: the wallpaper moves with the camera (zoom, parallax);
                                          # False: it is a static picture (no zoom, no shift, and no
                                          # animation of it during a 2D <-> 3D switch)
    rootimage_stars_visible = False       # True: the background stars are drawn over the wallpaper;
                                          # False: the wallpaper hides them (needs starfield = True)
    scenefx_opacity_inactive = 1.0
    scenefx_opacity_active = 1.0
    scenefx_shadow = False
    scenefx_shadow_color = "0x00000080"
    scenefx_shadow_color_focus = "0x000000b0"
    scenefx_shadow_blur_sigma = 20
    scenefx_shadow_blur_sigma_focus = 30
    scenefx_corner_radius = 0


# Number of tags (workspaces) of every monitor, 1..32. Every tag keeps its own windows,
# zoom, view and mode (space/orbital).
tags = 9


class Blur:
    blur = False
    blur_xray = False
    blur_radius = 5
    blur_num_passes = 2
    blur_noise = 0.02
    blur_brightness = 0.9
    blur_contrast = 0.9
    blur_saturation = 1.1


class Border_Details:
    # base border (borderpx), "start" ring (outer) and "end" ring (inner)
    borderpx = 8
    borderspx = 4
    borderepx = 2
    borderspx_offset = 4
    borderepx_negative_offset = 6
    border_color_type = "BrdStartEnd"     # BrdOriginal, BrdStart, BrdEnd, BrdStartEnd
    urgentcolor = "0xffffffff"
    bordercolor = "0x00000000"
    focuscolor = "0x00000000"
    borderscolor = "0x65727aff"
    borders_focuscolor = "0x8e9ea7ff"
    borders_urgentcolor = "0xe8e9e8ff"
    borderecolor = "0x20272aff"
    bordere_focuscolor = "0x20272aff"
    bordere_urgentcolor = "0x20272aff"


class Animations:
    animation_type_open = "zoom"          # zoom, fade, none
    animation_type_close = "zoom"
    zoom_initial_ratio = 0.35
    fadein_begin_opacity = 0.0
    fadeout_begin_opacity = 1.0
    animation_duration_open = 450
    animation_duration_close = 320
    animation_duration_focus = 220
    animation_duration_camera = 750       # flying to a planet
    animation_duration_mode = 950         # 2D <-> 3D switch
    animation_duration_zoom = 320         # zoom in / out steps
    animation_duration_impact = 700       # collision shockwave and pulse
    animation_duration_orbit = 500        # orbit rings fading in and out
    animation_duration_fly = 140          # one fly* / rotate* key press of the camera
    animation_duration_color = 420        # rootcolor / star_color / starfield / rootimage changing after a reload
    animation_type_tag = "slide"          # slide (whole view slides), fade (old windows fade out in place),
                                          # zoom (old windows play the close animation, new ones the open one), none
    animation_duration_tag = 400          # tag switch
    tag_slide_distance = 1.0              # slide: distance in monitor widths
    tag_slide_fadeout = 1.0               # slide: opacity the leaving windows end with (1.0 = no fade)
    tag_slide_fullview = False            # slide: True = windows and orbits slide whole, even the part that
                                          # is off screen; False = each tag is cut to the screen while it slides
    tag_animation_only_open = True        # zoom / fade: True = only the new windows play the open animation,
                                          # the old ones vanish at once; False = the old ones also play the
                                          # close animation
    animation_curve_open = "0.46, 1.0, 0.29, 0.99"
    animation_curve_close = "0.46, 1.0, 0.29, 0.99"
    animation_curve_focus = "0.46, 1.0, 0.29, 0.99"
    animation_curve_camera = "0.46, 1.0, 0.29, 0.99"
    animation_curve_mode = "0.65, 0.0, 0.35, 1.0"
    animation_curve_impact = "0.22, 1.0, 0.36, 1.0"
    animation_curve_opafadein = "0.46, 1.0, 0.29, 0.99"
    animation_curve_opafadeout = "0.5, 0.5, 0.5, 0.5"
    animation_curve_color = "0.4, 0.0, 0.2, 1.0"
    animation_curve_tag = "0.28, 0.67, 0.28, 1.04"


class Input:
    modkey = "super"                      # "super" or "alt": what MODKEY means
    keyboard_layout = "us"                # e.g. "us,ru"
    keyboard_options = "grp:win_space_toggle"
    repeat_rate = 25
    repeat_delay = 600
    cursor_size = 24
    cursor_theme = ""
    tap_to_click = True
    tap_and_drag = True
    drag_lock = False
    natural_scrolling = False
    disable_while_typing = True
    left_handed = False
    middle_button_emulation = False
    scroll_method = "LIBINPUT_CONFIG_SCROLL_2FG"
    click_method = "LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS"
    send_events_mode = "LIBINPUT_CONFIG_SEND_EVENTS_ENABLED"
    accel_profile = "LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE"
    accel_speed = 0.0
    button_map = "LIBINPUT_CONFIG_TAP_MAP_LRM"
    swipe_min_threshold = 20


class Orbital:
    # ---- planetary systems ------------------------------------------------
    orbit_gap = 36                  # free space between bodies on an orbit
    orbit_speed = 6.0              # satellite rotation, degrees/second (negative reverses)
    star_kepler = 1.5               # stars: outer orbits are slower by (R1/Rk)^kepler
    inclination = 0.0               # tilt of the orbit planes in degrees (visible in 3D)
    orbit_settle_rate = 5.0         # how fast radii and spacing ease after a change
    window_width = 1080             # size requested for new windows
    window_height = 696

    # ---- orbit rings ------------------------------------------------------
    orbit_visible = True
    orbit_color = "0x9db4ffff"
    orbit_opacity = 0.5
    orbit_thickness = 1.0           # pixels
    orbit_glow = False
    orbit_glow_width = 5.0
    orbit_glow_opacity = 0.12

    # ---- physics ----------------------------------------------------------
    mass_scale = 1.0                # mass = window area (megapixels) * mass_scale
    collision_scale = 1.12          # collision radius = 0.5 * sqrt(w*h) * collision_scale
    drag = 1.2                      # air resistance (1/s); natural glide
    stop_speed = 40.0               # below this speed windows brake harder
    restitution = 0.82              # bounciness 0..1
    max_speed = 7000.0
    collision_min_speed = 25.0      # gentler contacts do not break systems
    scatter = 0.9                   # how violently satellites fly apart on impact
    scatter_min = 260.0
    fling_gain = 1.0                # multiplier for the throw speed when you let go
    fling_sample_ms = 140           # wider window so flick release feels smooth

    # ---- effects ----------------------------------------------------------
    impact_effects = True           # shockwave ring and pulse on collisions
    impact_color = "0xdbe6ffff"
    pulse_strength = 0.045
    star_glow = False                # stars get a warm glow
    star_glow_color = "0xffc866a0"
    star_glow_sigma = 60
    starfield = False               # parallax stars in the background; they fade in/out on reload (animation_duration_color)
    star_count = 140
    star_color = "0xffffffff"       # colour of the background stars (fades to a new value on reload too)
    star_parallax = 1.0

    # ---- camera -----------------------------------------------------------
    start_mode = "space"            # "space" (2D) or "orbital" (3D)
    zoom_min = 0.015
    zoom_max = 3.0
    zoom_step = 1.09
    camera_distance = 1400.0        # eye distance, controls perspective strength
    orbital_pitch = 38.0            # 3D view angle in degrees (90 = top-down)
    orbital_yaw = 22.0
    fly_step = 160.0                # distance of one fly_* key press
    rotate_step = 6.0               # degrees of one camera_rotate_* key press
    follow_new_windows = True       # new windows become satellites of the focused system
    focus_fit = True                # zoom so that the whole focused system fits
    focus_fit_ratio = 0.8
    pan_inertia = True              # the canvas keeps gliding after you let go of a drag
    pan_friction = 2.0              # smooth natural ice-glide after release


# Commands started with the compositor.
autostart = [
    "fioren-bar",
]

# Window rules. appid/title are glob patterns.
#   role: "auto" | "planet" | "star" | "satellite" | "float"
#   tag:  1..tags, the window opens on this tag (default: the current one)
rules = [
    # {"appid": "pavucontrol", "role": "float"},
    # {"appid": "falkon", "tag": 2},
    # {"appid": "mpv", "role": "planet", "width": 1280, "height": 720},
]

# Outputs: [name substring or None, scale, transform, x, y]  (x/y -1: automatic)
monrules = [
    [None, 1.0, "WL_OUTPUT_TRANSFORM_NORMAL", -1, -1],
]

# Keyboard: [modifiers, keysym, action, argument]
# Modifiers are joined with "|": MODKEY SUPER ALT CTRL SHIFT.
# Actions: spawn killclient quit
#   togglemode detach togglestar toggleplanetary planetstack focusnext focusprev focusparent focuschild
#   cameracenter cameraoverview camerareset zoomin zoomout flyforward flyback flyleft flyright
#   flyup flydown rotateleft rotateright rotateup rotatedown toggleorbits
#   orbitspeed(+/-degrees) togglefullscreen focusmon sendmon chvt
#   view(tag) tag(tag: move the focused window) cycletag(+1/-1)
keys = [
    ["MODKEY", "a", "detach", None],                # satellite -> planet; planet/star: dissolve its orbits
    ["MODKEY", "o", "togglestar", None],            # planet <-> star (individual orbits)
    ["MODKEY|SHIFT", "p", "toggleplanetary", None], # swap with the centre; again to swap back
    ["MODKEY|SHIFT", "j", "planetstack", "1"],      # next window of the system becomes the planet
    ["MODKEY|SHIFT", "k", "planetstack", "-1"],     # previous one

    ["MODKEY|ALT", "m", "togglemode", None],
    ["MODKEY|ALT", "c", "orbitcenter", None],
    ["MODKEY|ALT", "l", "togglestar", None],
    ["MODKEY|ALT", "d", "toggleattach", None],
    ["MODKEY|ALT", "Return", "makecenter", None],
    ["MODKEY", "Return", "cameracenter", None],
    ["MODKEY", "t", "spawn", "underterm"],
    ["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"],
    ["MODKEY", "e", "spawn", "sh -c 'if [ -x \"$HOME/.local/bin/pcmanfm-qt\" ]; then exec \"$HOME/.local/bin/pcmanfm-qt\"; fi; exec pcmanfm-qt'"],
    ["MODKEY", "b", "spawn", "sh -c 'if [ -x \"$HOME/.local/bin/falkon\" ]; then exec \"$HOME/.local/bin/falkon\"; fi; exec falkon'"],
    ["MODKEY", "c", "spawn", "sh -c 'if [ -x \"$HOME/.local/bin/codium\" ]; then exec \"$HOME/.local/bin/codium\"; fi; f=\"\"; [ -e /proc/self/ns/user ] || f=\"--no-sandbox\"; exec codium --ozone-platform-hint=auto $f'"],
    ["MODKEY|ALT", "w", "spawn", "pkill -RTMIN+1 -x fioren-bar"],
    ["MODKEY", "v", "spawn", "pkill -RTMIN+2 -x fioren-bar"],
    ["MODKEY", "n", "spawn", "pkill -RTMIN+3 -x fioren-bar"],
    ["ALT", "p", "spawn", "pkill -RTMIN+4 -x fioren-bar"],
    ["NONE", "XF86PowerOff", "spawn", "pkill -RTMIN+7 -x fioren-bar"],
    ["MODKEY|SHIFT", "s", "spawn", "fioren-shot area"],
    ["MODKEY|CTRL", "s", "spawn", "fioren-shot timer5"],
    ["NONE", "Print", "spawn", "fioren-shot full"],
    ["MODKEY", "r", "spawn", "fioren-rec toggle"],
    ["NONE", "XF86MonBrightnessUp", "spawn", "/usr/local/bin/brightness up"],
    ["NONE", "XF86MonBrightnessDown", "spawn", "/usr/local/bin/brightness down"],
    ["NONE", "XF86AudioRaiseVolume", "spawn", "/usr/local/bin/volume up"],
    ["NONE", "XF86AudioLowerVolume", "spawn", "/usr/local/bin/volume down"],
    ["NONE", "XF86AudioMute", "spawn", "/usr/local/bin/volume mute"],
    ["NONE", "XF86AudioMicMute", "spawn", "/usr/local/bin/volume micmute"],
    ["NONE", "XF86KbdBrightnessUp", "spawn", "/usr/local/bin/fioren-hwctl kbd up"],
    ["NONE", "XF86KbdBrightnessDown", "spawn", "/usr/local/bin/fioren-hwctl kbd down"],
    ["NONE", "XF86KbdLightOnOff", "spawn", "/usr/local/bin/fioren-hwctl kbd cycle"],
    ["NONE", "XF86TouchpadToggle", "toggletouchpad", None],
    ["SUPER|CTRL", "XF86TouchpadToggle", "toggletouchpad", None],
    ["NONE", "XF86TouchpadOn", "touchpad", "on"],
    ["NONE", "XF86TouchpadOff", "touchpad", "off"],
    ["MODKEY|SHIFT", "t", "toggletouch", None],
    ["MODKEY|ALT", "n", "spawn", "/usr/local/bin/fioren-hwctl numpad toggle"],
    ["MODKEY", "q", "killclient", None],
    ["MODKEY|SHIFT", "q", "quit", None],
    ["MODKEY", "f", "togglefullscreen", None],
    ["MODKEY|SHIFT", "f", "togglefill", None],

    ["MODKEY", "Tab", "focusnext", None],
    ["MODKEY|SHIFT", "Tab", "focusprev", None],
    ["MODKEY", "Up", "focusup", None],
    ["MODKEY", "Down", "focusdown", None],
    ["MODKEY", "grave", "cameraoverview", None],    # zoom out to see every system, again to return
    ["MODKEY", "0", "camerareset", None],
    # Zoom hanya lewat SUPER+ALT + 2-finger scroll
    ["MODKEY", "p", "toggleorbits", None],
    ["MODKEY", "bracketright", "orbitspeed", "2"],
    ["MODKEY", "bracketleft", "orbitspeed", "-2"],

    ["MODKEY", "w", "flyforward", None],
    ["MODKEY", "s", "flyback", None],
    ["MODKEY", "j", "flyleft", None],
    ["MODKEY", "l", "flyright", None],
    ["MODKEY|CTRL", "w", "flyup", None],
    ["MODKEY|ALT", "Left", "rotateleft", None],
    ["MODKEY|ALT", "Right", "rotateright", None],
    ["MODKEY|ALT", "Up", "rotateup", None],
    ["MODKEY|ALT", "Down", "rotatedown", None],

    ["MODKEY", "comma", "focusmon", "-1"],
    ["MODKEY", "period", "focusmon", "1"],
    ["MODKEY|SHIFT", "comma", "sendmon", "-1"],
    ["MODKEY|SHIFT", "period", "sendmon", "1"],

    ["MODKEY", "Right", "focusright", None],
    ["MODKEY", "Left", "focusleft", None],
    ["MODKEY|CTRL", "Right", "cycletag", "1"],
    ["MODKEY|CTRL", "Left", "cycletag", "-1"],
    ["MODKEY|SHIFT", "Left", "resizeleft", None],
    ["MODKEY|SHIFT", "Right", "resizeright", None],
    ["MODKEY|SHIFT", "Up", "resizeup", None],
    ["MODKEY|SHIFT", "Down", "resizedown", None],
]

# Virtual terminals: CTRL+ALT+F1..F12.
for vt in range(1, 13):
    keys.append(["CTRL|ALT", "F%d" % vt, "chvt", str(vt)])

# Tags: MODKEY+1..9 shows a tag, MODKEY+SHIFT+1..9 sends the focused window there.
for n in range(1, 10):
    keys.append(["MODKEY", str(n), "view", str(n)])
    keys.append(["MODKEY|SHIFT", str(n), "tag", str(n)])

# Mouse: [click target, modifiers, button, action, argument]
#   targets: ClkClient (over a window), ClkRoot (empty space)
#   actions: moveresize(move|resize) move2 camerapan focusfly zoomin zoomout
buttons = [
    ["ClkClient", "NONE", "BTN_LEFT", "focusfly", None],
    ["ClkClient", "MODKEY", "BTN_LEFT", "move2", None],
    ["ClkClient", "MODKEY", "BTN_RIGHT", "moveresize", "resize"],
    ["ClkClient", "MODKEY|ALT", "BTN_LEFT", "camerapan", None],
    ["ClkRoot", "MODKEY|ALT", "BTN_LEFT", "camerapan", None],
    ["ClkClient", "MODKEY|ALT", "SCROLL_UP", "zoomin", None],
    ["ClkClient", "MODKEY|ALT", "SCROLL_DOWN", "zoomout", None],
    ["ClkRoot", "MODKEY|ALT", "SCROLL_UP", "zoomin", None],
    ["ClkRoot", "MODKEY|ALT", "SCROLL_DOWN", "zoomout", None],
]

# Touchpad gestures. Every row is [kind, ..., action, argument]; they are reloaded with the file.
#   SWIPE   ["SWIPE", "left|right|up|down", fingers, action, arg]
#           one action when the swipe is over (no modifier is checked).
#   TRAVEL  ["TRAVEL", "MODS", fingers, action, arg]
#           while MODS are held (MODKEY SUPER ALT CTRL SHIFT joined with "|", or "NONE") and `fingers`
#           fingers move on the touchpad, the touchpad acts like a mouse with a held button: the
#           action gets the movement of the fingers instead of the mouse. Drag actions are canvasdrag
#           (also called camerapan), moveresize with "move" / "resize" / "move2"; any other action
#           simply runs once when the fingers go down. It takes the fingers away from SWIPE.
#   TZOOM   ["TZOOM", "ZoomRoot|ZoomClient", "in|out", fingers, action, arg]
#           pinch with `fingers` fingers while the pointer is over empty space (ZoomRoot) or over a
#           window (ZoomClient). "in" = the fingers come together, "out" = they spread. zoomin and
#           zoomout follow the fingers continuously; any other action runs once per zoom_step.
#   TROTATE ["TROTATE", "RotateRoot|RotateClient", "left|right", fingers, action, arg]
#           twisting `fingers` fingers (left = counterclockwise). rotateleft / rotateright turn the
#           camera continuously with the fingers; any other action runs once per 20 degrees.
#   PINCH   ["PINCH", "in|out", fingers, action, arg]   one action when a pinch is over (old kind).
gestures = [
    ["SWIPE", "left", 3, "focusnext", None],
    ["SWIPE", "right", 3, "focusprev", None],
    ["SWIPE", "up", 4, "togglemode", None],
]
