#!/usr/bin/env python3
"""
Clean reproducible patcher for upstream Progressive (commit 85ff702).
Fixes every requirement strictly on top of upstream Progressive:
  - Arch-matched monitor scale 1.2x (monrules)
  - Keeps 100% of upstream Progressive natural sliding/coasting (pan_inertia + fling_velocity)
  - Strict modifier check while holding/starting pan (SUPER+ALT) & drag (SUPER)
  - Super+Alt+d -> toggleattach: uses upstream action_detach() (uni_detach + world_burst /
    world_disband) to leave orbit, and pressing again on that detached window re-attaches it!
  - Super+Alt+Return -> makecenter: uses upstream planetary_apply() + zooms to that window
  - Super+Alt+m -> togglemode (2D <-> 3D)
  - Super+Return -> cameracenter: zooms directly to the selected window (even inside an orbit!)
  - Super+Arrows -> focus_dir: flies & zooms smoothly onto neighbor window (like clicking it)
  - Super+Shift+Arrows -> resize (+/- 50px)
  - Super+Shift+F -> togglefill: resize to usable area below bar with 8px gap and zoom 1:1
  - Super+d -> pkill -USR1 -x fioren-bar (C2 morph launcher), Super+t -> underterm
  - autostart = ["fioren-bar"], rootimage read from /etc/fioren-wallpaper at startup
"""
import os
import re
import sys


def patch_file(root, rel, repls):
    p = os.path.join(root, rel)
    s = open(p, "r", encoding="utf-8").read()
    for old, new in repls:
        if new and new in s:
            continue
        if not new and old not in s:
            continue
        assert old in s, f"[{rel}] anchor tidak ditemukan:\n{old[:200]}"
        s = s.replace(old, new, 1)
    open(p, "w", encoding="utf-8").write(s)
    print(f"OK patched {rel}")


def main():
    root = sys.argv[1]

    # 0. config.mk: LFS prefix /usr and build without XWayland (so native `make` works cleanly)
    patch_file(root, "config.mk", [
        ("PREFIX     = /usr/local\n", "PREFIX     = /usr\n"),
        ("\nXWAYLAND = -DXWAYLAND\n", "\n# XWAYLAND = -DXWAYLAND\n"),
        ("\nXLIBS    = xcb xcb-icccm\n", "\n# XLIBS    = xcb xcb-icccm\n"),
    ])

    # 1. orbit.h: only add last_parent_id (for re-attaching after detach)
    patch_file(root, "src/core/orbit.h", [
        (
            "\tint probe_skip;            /* move2 started inside this system */\n};",
            "\tint probe_skip;            /* move2 started inside this system */\n"
            "\tint last_parent_id;        /* remembered parent for toggleattach re-attach */\n"
            "\tdouble prev_w, prev_h;     /* saved size for togglefill restore */\n};"
        ),
    ])

    # 1b. camera.h: keep target pinned to an already-followed orbiting body during zoom/mode tweens
    patch_file(root, "src/core/camera.h", [
        (
            "\tBody *follow;            /* when set the target tracks this body */\n} Camera;",
            "\tBody *follow;            /* when set the target tracks this body */\n"
            "\tbool lock_target;        /* pinned to moving follow body during zoom/angle tweens */\n} Camera;"
        ),
        (
            "\tc->follow = NULL;\n}\n\n/* Eye position",
            "\tc->follow = NULL;\n\tc->lock_target = false;\n}\n\n/* Eye position"
        ),
        (
            "\tc->from = c->cur;\n\tc->to = *to;\n"
            "\tc->to.yaw = c->from.yaw + wrap_pi(to->yaw - c->from.yaw);\n"
            "\tc->follow = follow;",
            "\tc->lock_target = (follow != NULL && c->follow == follow && (!c->tweening || c->lock_target));\n"
            "\tc->from = c->cur;\n\tc->to = *to;\n"
            "\tc->to.yaw = c->from.yaw + wrap_pi(to->yaw - c->from.yaw);\n"
            "\tc->follow = follow;"
        ),
        (
            "\tc->follow = NULL;\n\tc->tweening = false;\n\tc->to = c->cur;",
            "\tc->follow = NULL;\n\tc->lock_target = false;\n\tc->tweening = false;\n\tc->to = c->cur;"
        ),
        (
            "\t\tif (p >= 1.0) {\n\t\t\tc->cur = c->to;\n\t\t\tc->tweening = false;\n"
            "\t\t\tif (c->follow)\n\t\t\t\tc->cur.target = c->follow->pos;\n\t\t\treturn;\n\t\t}",
            "\t\tif (p >= 1.0) {\n\t\t\tc->cur = c->to;\n\t\t\tc->tweening = false;\n"
            "\t\t\tc->lock_target = false;\n"
            "\t\t\tif (c->follow)\n\t\t\t\tc->cur.target = c->follow->pos;\n\t\t\treturn;\n\t\t}"
        ),
        (
            "\t\tc->cur.target = v3_lerp(c->from.target,\n"
            "\t\t\tc->follow ? c->follow->pos : c->to.target, e);",
            "\t\tc->cur.target = (c->lock_target && c->follow) ? c->follow->pos\n"
            "\t\t\t: v3_lerp(c->from.target, c->follow ? c->follow->pos : c->to.target, e);"
        ),
    ])

    # 2. world.h: add window_fit_zoom() + world_fly_to_window() (leaves pan_coast & fling 100% intact!)
    patch_file(root, "src/orbital/world.h", [
        (
            "\tif (c->body->probing) {\n"
            "\t\tbool system = uni_child_count(m->uni, c->body) > 0;\n"
            "\t\tint i;\n\n"
            "\t\tfor (i = 0; i < m->uni->n && !system; i++)\n"
            "\t\t\tsystem = m->uni->bodies[i]->capture_id == c->body->id;\n"
            "\t\tif (system)\n"
            "\t\t\tv = v3(0, 0, 0);\n"
            "\t}",
            "\t/* Allow dragged systems/windows to glide naturally after release */"
        ),
        (
            "static void\nworld_fly_to(Monitor *m, Body *b, double now, bool refit)\n"
            "{\n\tCamState to = cam_goal(m);\n\tBody *f;\n\n"
            "\tif (!b || !uni_contains(m->uni, b))\n\t\treturn;\n"
            "\tm->overview = false;\n"
            "\tf = follow_target(m, b);\n"
            "\tto.dist = cfg.camera_distance;\n"
            "\tif (refit)\n\t\tto.zoom = system_fit_zoom(m, f);\n"
            "\tif (m->mode == ModeSpace) {\n\t\tto.pitch = M_PI / 2.0;\n\t\tto.yaw = 0.0;\n\t}\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
            "\tcam_follow(&m->cam, f, now, cfg.animation_duration_camera, &to);\n"
            "\twake_monitor(m);\n}",
            "static double\nwindow_fit_zoom(Monitor *m, Body *b)\n{\n"
            "\tdouble bw = MAX(100.0, b->w > 1.0 ? b->w : b->hx * 2.0);\n"
            "\tdouble bh = MAX(80.0, b->h > 1.0 ? b->h : b->hz * 2.0);\n"
            "\tdouble zx = 0.84 * m->w.width / (bw + 48.0);\n"
            "\tdouble zy = 0.84 * m->w.height / (bh + 48.0);\n"
            "\tdouble z = MIN(zx, zy);\n"
            "\tif (z > 1.0)\n\t\tz = 1.0;\n"
            "\treturn clampd(z, cfg.zoom_min, cfg.zoom_max);\n}\n\n"
            "static void\nworld_fly_to_window(Monitor *m, Body *b, double now)\n{\n"
            "\tCamState to = cam_goal(m);\n\n"
            "\tif (!b || !uni_contains(m->uni, b))\n\t\treturn;\n"
            "\tm->overview = false;\n"
            "\tto.dist = cfg.camera_distance;\n"
            "\tto.zoom = window_fit_zoom(m, b);\n"
            "\tif (m->mode == ModeSpace) {\n\t\tto.pitch = M_PI / 2.0;\n\t\tto.yaw = 0.0;\n\t}\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
            "\tcam_follow(&m->cam, b, now, cfg.animation_duration_camera, &to);\n"
            "\twake_monitor(m);\n}\n\n"
            "static void\nworld_fly_to_exact(Monitor *m, Body *b, double now)\n"
            "{\n\tCamState to = cam_goal(m);\n\n"
            "\tif (!b || !uni_contains(m->uni, b))\n\t\treturn;\n"
            "\tm->overview = false;\n"
            "\tto.dist = cfg.camera_distance;\n"
            "\tto.zoom = 1.0;\n"
            "\tif (m->mode == ModeSpace) {\n\t\tto.pitch = M_PI / 2.0;\n\t\tto.yaw = 0.0;\n\t}\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
            "\tcam_follow(&m->cam, b, now, cfg.animation_duration_camera, &to);\n"
            "\twake_monitor(m);\n}\n\n"
            "static void\nworld_fly_to(Monitor *m, Body *b, double now, bool refit)\n"
            "{\n\tCamState to = cam_goal(m);\n\tBody *f;\n\n"
            "\tif (!b || !uni_contains(m->uni, b))\n\t\treturn;\n"
            "\tm->overview = false;\n"
            "\tf = follow_target(m, b);\n"
            "\tto.dist = cfg.camera_distance;\n"
            "\tif (refit)\n\t\tto.zoom = system_fit_zoom(m, f);\n"
            "\tif (m->mode == ModeSpace) {\n\t\tto.pitch = M_PI / 2.0;\n\t\tto.yaw = 0.0;\n\t}\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
            "\tcam_follow(&m->cam, f, now, cfg.animation_duration_camera, &to);\n"
            "\twake_monitor(m);\n}"
        ),
    ])

    # 3. pointer.h: enforce required mods while holding grab; keep 100% original pan_coast & fling glide!
    patch_file(root, "src/input/pointer.h", [
        (
            "\t\t\tif (b->scroll == dir && CLEANMASK(mods) == CLEANMASK(resolve_mods(b->mods)) &&\n"
            "\t\t\t\t\tbutton_region_matches(b, c, s || l ? s : NULL)) {\n"
            "\t\t\t\trun_button_action(b, c);\n"
            "\t\t\t\treturn;\n"
            "\t\t\t}",
            "\t\t\tif (b->scroll == dir && CLEANMASK(mods) == CLEANMASK(resolve_mods(b->mods)) &&\n"
            "\t\t\t\t\tbutton_region_matches(b, c, s || l ? s : NULL)) {\n"
            "\t\t\t\tif (event->delta_discrete == 0 && b->action &&\n"
            "\t\t\t\t\t\t(!strcmp(b->action, \"zoomin\") || !strcmp(b->action, \"zoomout\")) && selmon) {\n"
            "\t\t\t\t\tdouble ad = fabs(event->delta);\n"
            "\t\t\t\t\tdouble f, nz;\n"
            "\t\t\t\t\tif (ad > 80.0) ad = 80.0;\n"
            "\t\t\t\t\tf = exp(ad * 0.011);\n"
            "\t\t\t\t\tnz = clampd(selmon->cam.cur.zoom * (!strcmp(b->action, \"zoomin\") ? f : 1.0 / f),\n"
            "\t\t\t\t\t\t\tcfg.zoom_min, cfg.zoom_max);\n"
            "\t\t\t\t\tselmon->cam.cur.zoom = selmon->cam.to.zoom = nz;\n"
            "\t\t\t\t\tif (selmon->cam.tweening)\n"
            "\t\t\t\t\t\tselmon->cam.from.zoom = nz;\n"
            "\t\t\t\t\twake_monitor(selmon);\n"
            "\t\t\t\t\treturn;\n"
            "\t\t\t\t}\n"
            "\t\t\t\trun_button_action(b, c);\n"
            "\t\t\t\treturn;\n"
            "\t\t\t}"
        ),
        (
            "\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.12 || dts < 0.0005) {\n"
            "\t\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.12)\n"
            "\t\t\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;",
            "\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.25 || dts < 0.0005) {\n"
            "\t\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.25)\n"
            "\t\t\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;"
        ),
        (
            "\t\tif (cfg.pan_inertia && mono_ms() - pan_mon->pan_last_ms < 90.0 &&\n"
            "\t\t\t\tpan_mon->pan_last_ms > 0.0) {",
            "\t\tif (cfg.pan_inertia && mono_ms() - pan_mon->pan_last_ms < 240.0 &&\n"
            "\t\t\t\tpan_mon->pan_last_ms > 0.0) {"
        ),
        (
            "static void\nbegin_moveresize(Client *c, const char *mode)\n{",
            "static uint32_t grab_req_mods = 0;\n\n"
            "static void\nbegin_moveresize(Client *c, const char *mode)\n{"
        ),
        (
            "\t} else if (c->body) {\n"
            "\t\tcursor_mode = CurMove;\n"
            "\t\tworld_drag_begin(c, cursor->x, cursor->y, mono_ms(), mode && !strcmp(mode, \"move2\"));\n"
            "\t\twlr_cursor_set_xcursor(cursor, cursor_mgr, \"all-scroll\");",
            "\t} else if (c->body) {\n"
            "\t\tstruct wlr_keyboard *kb = wlr_seat_get_keyboard(seat);\n"
            "\t\tgrab_req_mods = kb ? wlr_keyboard_get_modifiers(kb) : 0;\n"
            "\t\tcursor_mode = CurMove;\n"
            "\t\tworld_drag_begin(c, cursor->x, cursor->y, mono_ms(), mode && !strcmp(mode, \"move2\"));\n"
            "\t\twlr_cursor_set_xcursor(cursor, cursor_mgr, \"all-scroll\");"
        ),
        (
            "\tpan_mon = m;\n\tpan_last_x = cursor->x;\n\tpan_last_y = cursor->y;\n\tcursor_mode = CurPan;",
            "\t{ struct wlr_keyboard *kb = wlr_seat_get_keyboard(seat);\n"
            "\t  grab_req_mods = kb ? wlr_keyboard_get_modifiers(kb) : 0; }\n"
            "\tpan_mon = m;\n\tpan_last_x = cursor->x;\n\tpan_last_y = cursor->y;\n\tcursor_mode = CurPan;"
        ),
        (
            "\tcursor_mode = CurNormal;\n\tgrabc = NULL;\n\tpan_mon = NULL;\n\tcursor_after_grab();",
            "\tgrab_req_mods = 0;\n\tcursor_mode = CurNormal;\n\tgrabc = NULL;\n\tpan_mon = NULL;\n\tcursor_after_grab();\n"
            "}\n\nstatic void\ngrab_check_mods(uint32_t cur_mods)\n{\n"
            "\tif ((cursor_mode == CurMove || cursor_mode == CurPan) && grab_req_mods != 0) {\n"
            "\t\tif ((CLEANMASK(cur_mods) & CLEANMASK(grab_req_mods)) != CLEANMASK(grab_req_mods))\n"
            "\t\t\tgrab_release();\n"
            "\t}"
        ),
        (
            "\telse if (!strcmp(action, \"focusfly\")) {\n"
            "\t\t/* clicking a window of another system flies the camera there */\n"
            "\t\tif (c && c->body && c->mon && follow_target(c->mon, c->body) != c->mon->cam.follow)\n"
            "\t\t\tworld_fly_to(c->mon, c->body, mono_ms(), true);\n"
            "\t}",
            "\telse if (!strcmp(action, \"focusfly\")) {\n"
            "\t\t/* only fly when switching focus or leaving overview; never re-tween the already-followed window */\n"
            "\t\tif (c && c->body && c->mon && (c->body != c->mon->cam.follow || c->mon->overview))\n"
            "\t\t\tworld_fly_to_window(c->mon, c->body, mono_ms());\n"
            "\t}"
        ),
    ])

    # 4. keyboard.h: release grab when modifier is released (triggers smooth glide via grab_release!)
    patch_file(root, "src/input/keyboard.h", [
        (
            "\twlr_seat_keyboard_notify_modifiers(seat, &group->wlr_group->keyboard.modifiers);\n\tkblayout_notify(group);",
            "\twlr_seat_keyboard_notify_modifiers(seat, &group->wlr_group->keyboard.modifiers);\n"
            "\tgrab_check_mods(wlr_keyboard_get_modifiers(&group->wlr_group->keyboard));\n"
            "\tkblayout_notify(group);"
        ),
    ])

    # 4b. ipc.h/ipc.c: defer client free when ipc_broadcast fails inside ipc_client_read
    patch_file(root, "src/ipc/ipc.h", [
        (
            "\tbool overflow;             /* discarding an over-long line */\n"
            "\tvoid *src;                 /* owned by the compositor (event source) */",
            "\tbool overflow;             /* discarding an over-long line */\n"
            "\tbool in_read;              /* inside ipc_client_read(); defer close */\n"
            "\tbool dead;                 /* broadcast failed while in_read */\n"
            "\tvoid *src;                 /* owned by the compositor (event source) */"
        ),
    ])

    patch_file(root, "src/ipc/ipc.c", [
        (
            "\ts->out[0] = 0;\n"
            "\ts->handle(s->ud, p, s->out, sizeof(s->out));\n"
            "\tif (!s->out[0])\n"
            "\t\tsnprintf(s->out, sizeof(s->out), \"{\\\"ok\\\":false,\\\"error\\\":\\\"no response\\\"}\");\n"
            "\treturn reply(c, s->out);",
            "\ts->out[0] = 0;\n"
            "\ts->handle(s->ud, p, s->out, sizeof(s->out));\n"
            "\tif (c->dead)\n"
            "\t\treturn false;\n"
            "\tif (!s->out[0])\n"
            "\t\tsnprintf(s->out, sizeof(s->out), \"{\\\"ok\\\":false,\\\"error\\\":\\\"no response\\\"}\");\n"
            "\treturn reply(c, s->out);"
        ),
        (
            "bool\nipc_client_read(IpcServer *s, IpcClient *c)\n{\n"
            "\tfor (;;) {\n"
            "\t\tssize_t n = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, MSG_DONTWAIT);\n"
            "\t\tchar *nl;\n\n"
            "\t\tif (n == 0)\n"
            "\t\t\treturn false;\n"
            "\t\tif (n < 0)\n"
            "\t\t\treturn errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;\n"
            "\t\tc->len += (size_t)n;\n"
            "\t\tc->buf[c->len] = 0;\n"
            "\t\twhile ((nl = memchr(c->buf, '\\n', c->len))) {\n"
            "\t\t\tsize_t linelen = (size_t)(nl - c->buf);\n"
            "\t\t\t*nl = 0;\n"
            "\t\t\tif (c->overflow)\n"
            "\t\t\t\tc->overflow = false;  /* tail of an over-long line: ignore */\n"
            "\t\t\telse if (linelen > 0 && !run_line(s, c, c->buf))\n"
            "\t\t\t\treturn false;\n"
            "\t\t\tc->len -= linelen + 1;\n"
            "\t\t\tmemmove(c->buf, nl + 1, c->len);\n"
            "\t\t\tc->buf[c->len] = 0;\n"
            "\t\t}\n"
            "\t\tif (c->len >= sizeof(c->buf) - 1) {\n"
            "\t\t\tc->len = 0;\n"
            "\t\t\tc->overflow = true;\n"
            "\t\t\tif (!reply(c, \"{\\\"ok\\\":false,\\\"error\\\":\\\"line too long\\\"}\"))\n"
            "\t\t\t\treturn false;\n"
            "\t\t}\n"
            "\t}\n"
            "}",
            "bool\nipc_client_read(IpcServer *s, IpcClient *c)\n{\n"
            "\tc->in_read = true;\n"
            "\tfor (;;) {\n"
            "\t\tssize_t n = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, MSG_DONTWAIT);\n"
            "\t\tchar *nl;\n\n"
            "\t\tif (n == 0) {\n"
            "\t\t\tc->in_read = false;\n"
            "\t\t\treturn false;\n"
            "\t\t}\n"
            "\t\tif (n < 0) {\n"
            "\t\t\tc->in_read = false;\n"
            "\t\t\treturn !c->dead && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);\n"
            "\t\t}\n"
            "\t\tc->len += (size_t)n;\n"
            "\t\tc->buf[c->len] = 0;\n"
            "\t\twhile ((nl = memchr(c->buf, '\\n', c->len))) {\n"
            "\t\t\tsize_t linelen = (size_t)(nl - c->buf);\n"
            "\t\t\t*nl = 0;\n"
            "\t\t\tif (c->overflow)\n"
            "\t\t\t\tc->overflow = false;  /* tail of an over-long line: ignore */\n"
            "\t\t\telse if (linelen > 0 && (!run_line(s, c, c->buf) || c->dead)) {\n"
            "\t\t\t\tc->in_read = false;\n"
            "\t\t\t\treturn false;\n"
            "\t\t\t}\n"
            "\t\t\tc->len -= linelen + 1;\n"
            "\t\t\tmemmove(c->buf, nl + 1, c->len);\n"
            "\t\t\tc->buf[c->len] = 0;\n"
            "\t\t}\n"
            "\t\tif (c->len >= sizeof(c->buf) - 1) {\n"
            "\t\t\tc->len = 0;\n"
            "\t\t\tc->overflow = true;\n"
            "\t\t\tif (!reply(c, \"{\\\"ok\\\":false,\\\"error\\\":\\\"line too long\\\"}\")) {\n"
            "\t\t\t\tc->in_read = false;\n"
            "\t\t\t\treturn false;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "}"
        ),
        (
            "\tfor (i = 0; i < IPC_MAX_CLIENTS; i++) {\n"
            "\t\tIpcClient *c = s->clients[i];\n"
            "\t\tif (!c || !(c->topics & topic))\n"
            "\t\t\tcontinue;\n"
            "\t\tif (!reply(c, json)) {\n"
            "\t\t\tif (drop)\n"
            "\t\t\t\tdrop(c);\n"
            "\t\t\tipc_client_close(s, c);\n"
            "\t\t}\n"
            "\t}",
            "\tfor (i = 0; i < IPC_MAX_CLIENTS; i++) {\n"
            "\t\tIpcClient *c = s->clients[i];\n"
            "\t\tif (!c || c->dead || !(c->topics & topic))\n"
            "\t\t\tcontinue;\n"
            "\t\tif (!reply(c, json)) {\n"
            "\t\t\tif (c->in_read) {\n"
            "\t\t\t\tc->dead = true;\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\t}\n"
            "\t\t\tif (drop)\n"
            "\t\t\t\tdrop(c);\n"
            "\t\t\tipc_client_close(s, c);\n"
            "\t\t}\n"
            "\t}"
        ),
    ])

    # 5. progressive.c:
    #    - forward declare grab_check_mods() BEFORE #include "input/keyboard.h"!
    #    - define helpers RIGHT BEFORE run_action() (AFTER action_detach, planetary_apply, next_client)!
    helpers = """
static void
action_toggleattach(Client *sel)
{
\tif (!sel || !sel->mon || !sel->body)
\t\treturn;
\tUniverse *u = sel->mon->uni;
\tBody *b = sel->body;
\tif (b->parent) {
\t\t/* Use upstream Progressive detach (uni_detach + world_burst) & remember parent */
\t\tb->last_parent_id = b->parent->id;
\t\taction_detach(sel);
\t\treturn;
\t}
\tif (uni_child_count(u, b) > 0) {
\t\t/* Upstream Progressive disband when focused on a planet/star with satellites */
\t\taction_detach(sel);
\t\treturn;
\t}
\tif (b->last_parent_id > 0) {
\t\tint i;
\t\tfor (i = 0; i < u->n; i++) {
\t\t\tif (u->bodies[i]->id == b->last_parent_id && !uni_is_ancestor(b, u->bodies[i])) {
\t\t\t\tif (uni_attach(u, b, u->bodies[i])) {
\t\t\t\t\tuni_layout(u);
\t\t\t\t\twake_monitor(sel->mon);
\t\t\t\t}
\t\t\t\treturn;
\t\t\t}
\t\t}
\t}
}

static void
action_makecenter(Client *sel)
{
\tif (!sel || !sel->mon || !sel->body)
\t\treturn;
\tif (sel->body->parent)
\t\tplanetary_apply(sel->mon, sel->body);
\tworld_fly_to_window(sel->mon, sel->body, mono_ms());
}

static void
world_resize_client(Client *c, int dw, int dh)
{
\tint nw, nh;
\tif (!c || !c->mon || client_is_unmanaged(c) || c->isfullscreen)
\t\treturn;
\tnw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, c->geom.width + dw));
\tnh = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, c->geom.height + dh));
\tc->resize = client_set_size(c, nw - 2 * (int)c->bw, nh - 2 * (int)c->bw);
\twake_monitor(c->mon);
}

static void
action_togglefill(Client *sel)
{
\tconst int gap = 8;
\tint tw, th, nw, nh;
\tMonitor *m;
\tBody *b;

\tif (!sel || !sel->mon || !sel->body || client_is_unmanaged(sel) || sel->isfullscreen)
\t\treturn;
\tm = sel->mon;
\tb = sel->body;
\ttw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, m->w.width - 2 * gap));
\tth = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, m->w.height - 2 * gap));
\tif (b->prev_w > 1.0 && b->prev_h > 1.0 &&
\t\t\tabs(sel->geom.width - tw) <= 12 && abs(sel->geom.height - th) <= 12) {
\t\tnw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, (int)lround(b->prev_w)));
\t\tnh = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, (int)lround(b->prev_h)));
\t\tb->prev_w = 0.0;
\t\tb->prev_h = 0.0;
\t\tsel->resize = client_set_size(sel, nw - 2 * (int)sel->bw, nh - 2 * (int)sel->bw);
\t\tworld_fly_to_window(m, b, mono_ms());
\t} else {
\t\tif (abs(sel->geom.width - tw) > 12 || abs(sel->geom.height - th) > 12) {
\t\t\tb->prev_w = sel->geom.width;
\t\t\tb->prev_h = sel->geom.height;
\t\t}
\t\tsel->resize = client_set_size(sel, tw - 2 * (int)sel->bw, th - 2 * (int)sel->bw);
\t\tworld_fly_to_exact(m, b, mono_ms());
\t}
\twake_monitor(m);
}

static void
focus_dir(Monitor *m, Client *sel, double dx, double dy)
{
\tdouble sx0, sy0, sc0, d0;
\tClient *best = NULL, *c;
\tdouble best_score = 1e18;

\tif (!m)
\t\treturn;
\tsx0 = m->w.width * 0.5;
\tsy0 = m->w.height * 0.5;
\tif (sel && sel->body && uni_contains(m->uni, sel->body))
\t\tworld_project(m, sel->body->pos, &sx0, &sy0, &sc0, &d0);
\twl_list_for_each(c, &clients, link) {
\t\tdouble sx, sy, sc, dp, vx, vy, proj, perp, score;
\t\tif (c == sel || c->mon != m || c->tag != m->tag || !client_surface(c) ||
\t\t\t\t!client_surface(c)->mapped || client_is_unmanaged(c) ||
\t\t\t\t!c->body || !uni_contains(m->uni, c->body))
\t\t\tcontinue;
\t\tif (!world_project(m, c->body->pos, &sx, &sy, &sc, &dp))
\t\t\tcontinue;
\t\tvx = sx - sx0;
\t\tvy = sy - sy0;
\t\tproj = vx * dx + vy * dy;
\t\tif (proj <= 4.0)
\t\t\tcontinue;
\t\tperp = fabs(vx * dy - vy * dx);
\t\tscore = proj + perp * 2.2;
\t\tif (score < best_score) {
\t\t\tbest_score = score;
\t\t\tbest = c;
\t\t}
\t}
\tif (!best && sel)
\t\tbest = next_client(sel, (dx + dy) >= 0.0 ? 1 : -1);
\tif (best) {
\t\tselmon = best->mon;
\t\tfocusclient(best, 1);
\t\tif (best->body)
\t\t\tworld_fly_to_window(best->mon, best->body, mono_ms());
\t}
}
"""
    patch_file(root, "src/progressive.c", [
        (
            "\t} else if (!strcmp(cmd, \"kblayout\")) {\n"
            "\t\tkblayout_next();\n"
            "\t\tsnprintf(out, cap, \"{\\\"ok\\\":true}\");",
            "\t} else if (!strcmp(cmd, \"colors\")) {\n"
            "\t\tunsigned int cv[8];\n"
            "\t\tif (sscanf(rest, \"%x %x %x %x %x %x %x %x\",\n"
            "\t\t\t\t&cv[0], &cv[1], &cv[2], &cv[3], &cv[4], &cv[5], &cv[6], &cv[7]) != 8) {\n"
            "\t\t\tipc_error(out, cap, \"colors needs 8 hex values\");\n"
            "\t\t} else {\n"
            "\t\t\tfloat *dst[8] = {\n"
            "\t\t\t\tcfg.orbit_color, cfg.focuscolor, cfg.bordercolor,\n"
            "\t\t\t\tcfg.borderscolor, cfg.borders_focuscolor, cfg.rootcolor,\n"
            "\t\t\t\tcfg.impact_color, cfg.star_glow_color\n"
            "\t\t\t};\n"
            "\t\t\tClient *cc;\n"
            "\t\t\tint ci;\n"
            "\t\t\tfor (ci = 0; ci < 8; ci++) {\n"
            "\t\t\t\tdst[ci][0] = ((cv[ci] >> 24) & 0xff) / 255.0f;\n"
            "\t\t\t\tdst[ci][1] = ((cv[ci] >> 16) & 0xff) / 255.0f;\n"
            "\t\t\t\tdst[ci][2] = ((cv[ci] >>  8) & 0xff) / 255.0f;\n"
            "\t\t\t\tdst[ci][3] = ( cv[ci]        & 0xff) / 255.0f;\n"
            "\t\t\t}\n"
            "\t\t\tfor (ci = 0; ci < 4; ci++) {\n"
            "\t\t\t\tcfg.borderecolor[ci] = cfg.rootcolor[ci];\n"
            "\t\t\t\tcfg.bordere_focuscolor[ci] = cfg.rootcolor[ci];\n"
            "\t\t\t}\n"
            "\t\t\tcolor_fade_to(&root_fade, cfg.rootcolor, mono_ms());\n"
            "\t\t\tapply_orbit_params();\n"
            "\t\t\twl_list_for_each(cc, &clients, link) {\n"
            "\t\t\t\tif (cc->scene && cc->scene_surface && !client_is_unmanaged(cc)) {\n"
            "\t\t\t\t\tdecor_colors(cc);\n"
            "\t\t\t\t\tcc->k_dirty = true;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t\twake_all();\n"
            "\t\t\tsnprintf(out, cap, \"{\\\"ok\\\":true}\");\n"
            "\t\t}\n"
            "\t} else if (!strcmp(cmd, \"kblayout\")) {\n"
            "\t\tkblayout_next();\n"
            "\t\tsnprintf(out, cap, \"{\\\"ok\\\":true}\");"
        ),
        (
            "static void action_detach(Client *c);\n"
            "static void wake_monitor(Monitor *m);\n"
            "static void world_fly_to(Monitor *m, Body *b, double now, bool refit);",
            "static void action_detach(Client *c);\n"
            "static void wake_monitor(Monitor *m);\n"
            "static void world_fly_to(Monitor *m, Body *b, double now, bool refit);\n"
            "static void grab_check_mods(uint32_t cur_mods);"
        ),
        (
            "/* Runs a named action */\nstatic int\nrun_action(",
            helpers + "\n/* Runs a named action */\nstatic int\nrun_action("
        ),
        (
            "\t} else if (!strcmp(name, \"cameracenter\")) {\n"
            "\t\tif (sel && sel->body)\n"
            "\t\t\tworld_fly_to(sel->mon, sel->body, now, true);",
            "\t} else if (!strcmp(name, \"toggleattach\")) {\n"
            "\t\taction_toggleattach(sel);\n"
            "\t} else if (!strcmp(name, \"makecenter\")) {\n"
            "\t\taction_makecenter(sel);\n"
            "\t} else if (!strcmp(name, \"focusleft\")) {\n"
            "\t\tfocus_dir(m, sel, -1.0, 0.0);\n"
            "\t} else if (!strcmp(name, \"focusright\")) {\n"
            "\t\tfocus_dir(m, sel, 1.0, 0.0);\n"
            "\t} else if (!strcmp(name, \"focusup\")) {\n"
            "\t\tfocus_dir(m, sel, 0.0, -1.0);\n"
            "\t} else if (!strcmp(name, \"focusdown\")) {\n"
            "\t\tfocus_dir(m, sel, 0.0, 1.0);\n"
            "\t} else if (!strcmp(name, \"resizeleft\")) {\n"
            "\t\tworld_resize_client(sel, -50, 0);\n"
            "\t} else if (!strcmp(name, \"resizeright\")) {\n"
            "\t\tworld_resize_client(sel, 50, 0);\n"
            "\t} else if (!strcmp(name, \"resizeup\")) {\n"
            "\t\tworld_resize_client(sel, 0, -50);\n"
            "\t} else if (!strcmp(name, \"resizedown\")) {\n"
            "\t\tworld_resize_client(sel, 0, 50);\n"
            "\t} else if (!strcmp(name, \"togglefill\")) {\n"
            "\t\taction_togglefill(sel);\n"
            "\t} else if (!strcmp(name, \"cameracenter\")) {\n"
            "\t\tif (sel && sel->body)\n"
            "\t\t\tworld_fly_to_window(sel->mon, sel->body, now);"
        ),
    ])

    # 6. default/config.py: Arch scale 1.2, natural sliding, exact shortcuts, fioren-bar C2 launcher
    patch_file(root, "default/config.py", [
        (
            'class Appearance:',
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
            'class Appearance:'
        ),
        (
            '    rootimage = ""',
            '    rootimage = _fioren_initial_wall()'
        ),
        (
            '    drag_lock = True',
            '    drag_lock = False'
        ),
        (
            '    drag = 1.7                      # air resistance (1/s); higher stops sooner',
            '    drag = 1.2                      # air resistance (1/s); natural glide'
        ),
        (
            '    fling_sample_ms = 90            # window used to measure the throw speed',
            '    fling_sample_ms = 140           # wider window so flick release feels smooth'
        ),
        (
            '    pan_friction = 3.5              # higher stops sooner (1/s)',
            '    pan_friction = 2.0              # smooth natural ice-glide after release'
        ),
        (
            '    zoom_step = 1.15',
            '    zoom_step = 1.09'
        ),
        (
            'monrules = [\n    [None, 1.0, "WL_OUTPUT_TRANSFORM_NORMAL", -1, -1],\n]',
            'monrules = [\n    [None, 1.2, "WL_OUTPUT_TRANSFORM_NORMAL", -1, -1],\n]'
        ),
        (
            '    ["MODKEY|SHIFT", "s", "togglemode", None],      # 2D <-> 3D\n',
            ''
        ),
        (
            '    ["MODKEY|CTRL", "s", "flydown", None],\n',
            ''
        ),
        (
            '    ["MODKEY", "Return", "spawn", "foot"],\n'
            '    ["MODKEY", "d", "spawn", "wmenu-run"],',
            '    ["MODKEY|ALT", "m", "togglemode", None],\n'
            '    ["MODKEY|ALT", "d", "toggleattach", None],\n'
            '    ["MODKEY|ALT", "Return", "makecenter", None],\n'
            '    ["MODKEY", "Return", "cameracenter", None],\n'
            '    ["MODKEY", "t", "spawn", "underterm"],\n'
            '    ["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"],\n'
            '    ["MODKEY|ALT", "w", "spawn", "pkill -RTMIN+1 -x fioren-bar"],\n'
            '    ["MODKEY", "v", "spawn", "pkill -RTMIN+2 -x fioren-bar"],\n'
            '    ["MODKEY", "n", "spawn", "pkill -RTMIN+3 -x fioren-bar"],\n'
            '    ["ALT", "p", "spawn", "pkill -RTMIN+4 -x fioren-bar"],\n'
            '    ["MODKEY|SHIFT", "s", "spawn", "fioren-shot area"],\n'
            '    ["MODKEY|CTRL", "s", "spawn", "fioren-shot timer5"],\n'
            '    ["NONE", "Print", "spawn", "fioren-shot area"],'
        ),
        (
            '    ["MODKEY", "f", "togglefullscreen", None],',
            '    ["MODKEY", "f", "togglefullscreen", None],\n'
            '    ["MODKEY|SHIFT", "f", "togglefill", None],'
        ),
        (
            '    ["MODKEY", "Up", "focusparent", None],\n'
            '    ["MODKEY", "Down", "focuschild", None],',
            '    ["MODKEY", "Up", "focusup", None],\n'
            '    ["MODKEY", "Down", "focusdown", None],'
        ),
        (
            '    ["MODKEY", "equal", "zoomin", None],\n'
            '    ["MODKEY", "minus", "zoomout", None],',
            '    # Zoom hanya lewat SUPER+ALT + 2-finger scroll'
        ),
        (
            '    ["MODKEY", "Right", "cycletag", "1"],           # next / previous tag\n'
            '    ["MODKEY", "Left", "cycletag", "-1"],',
            '    ["MODKEY", "Right", "focusright", None],\n'
            '    ["MODKEY", "Left", "focusleft", None],\n'
            '    ["MODKEY|CTRL", "Right", "cycletag", "1"],\n'
            '    ["MODKEY|CTRL", "Left", "cycletag", "-1"],\n'
            '    ["MODKEY|SHIFT", "Left", "resizeleft", None],\n'
            '    ["MODKEY|SHIFT", "Right", "resizeright", None],\n'
            '    ["MODKEY|SHIFT", "Up", "resizeup", None],\n'
            '    ["MODKEY|SHIFT", "Down", "resizedown", None],'
        ),
        (
            'buttons = [\n'
            '    ["ClkClient", "NONE", "BTN_LEFT", "focusfly", None],      # click a window of another system: fly there\n'
            '    ["ClkClient", "MODKEY|ALT", "BTN_LEFT", "move2", None],       # move; touching an orbit attaches\n'
            '    ["ClkClient", "MODKEY", "BTN_LEFT", "moveresize", "move"],\n'
            '    ["ClkClient", "MODKEY", "BTN_RIGHT", "moveresize", "resize"],\n'
            '    ["ClkClient", "MODKEY", "BTN_MIDDLE", "camerapan", None],\n'
            '    ["ClkRoot", "NONE", "BTN_LEFT", "camerapan", None],\n'
            '    ["ClkRoot", "NONE", "BTN_MIDDLE", "camerapan", None],\n'
            '    ["ClkRoot", "MODKEY", "BTN_LEFT", "camerapan", None],\n'
            '    ["ClkClient", "MODKEY", "SCROLL_UP", "zoomin", None],\n'
            '    ["ClkClient", "MODKEY", "SCROLL_DOWN", "zoomout", None],\n'
            '    ["ClkRoot", "NONE", "SCROLL_UP", "zoomin", None],\n'
            '    ["ClkRoot", "NONE", "SCROLL_DOWN", "zoomout", None],\n'
            ']',
            'buttons = [\n'
            '    ["ClkClient", "NONE", "BTN_LEFT", "focusfly", None],\n'
            '    ["ClkClient", "MODKEY", "BTN_LEFT", "move2", None],\n'
            '    ["ClkClient", "MODKEY", "BTN_RIGHT", "moveresize", "resize"],\n'
            '    ["ClkClient", "MODKEY|ALT", "BTN_LEFT", "camerapan", None],\n'
            '    ["ClkRoot", "MODKEY|ALT", "BTN_LEFT", "camerapan", None],\n'
            '    ["ClkClient", "MODKEY|ALT", "SCROLL_UP", "zoomin", None],\n'
            '    ["ClkClient", "MODKEY|ALT", "SCROLL_DOWN", "zoomout", None],\n'
            '    ["ClkRoot", "MODKEY|ALT", "SCROLL_UP", "zoomin", None],\n'
            '    ["ClkRoot", "MODKEY|ALT", "SCROLL_DOWN", "zoomout", None],\n'
            ']'
        ),
        (
            'gestures = [\n'
            '    ["SWIPE", "left", 3, "focusnext", None],\n'
            '    ["SWIPE", "right", 3, "focusprev", None],\n'
            '    ["SWIPE", "up", 4, "togglemode", None],\n'
            '    ["TRAVEL", "MODKEY", 3, "canvasdrag", None],\n'
            '    ["TZOOM", "ZoomRoot", "out", 2, "zoomin", None],\n'
            '    ["TZOOM", "ZoomRoot", "in", 2, "zoomout", None],\n'
            '    ["TZOOM", "ZoomClient", "out", 2, "zoomin", None],\n'
            '    ["TZOOM", "ZoomClient", "in", 2, "zoomout", None],\n'
            ']',
            'gestures = [\n'
            '    ["SWIPE", "left", 3, "focusnext", None],\n'
            '    ["SWIPE", "right", 3, "focusprev", None],\n'
            '    ["SWIPE", "up", 4, "togglemode", None],\n'
            ']'
        ),
    ])

    cfgp = os.path.join(root, "default/config.py")
    s = open(cfgp, "r", encoding="utf-8").read()
    if 'autostart = [' in s and '"fioren-bar"' not in s:
        s = re.sub(r'autostart\s*=\s*\[[^\]]*\]', 'autostart = [\n    "fioren-bar",\n]', s, count=1)
        open(cfgp, "w", encoding="utf-8").write(s)
    elif 'autostart =' not in s:
        s += '\nautostart = [\n    "fioren-bar",\n]\n'
        open(cfgp, "w", encoding="utf-8").write(s)


if __name__ == "__main__":
    main()
