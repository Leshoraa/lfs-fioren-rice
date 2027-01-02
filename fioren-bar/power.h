#ifndef FIOREN_POWER_H
#define FIOREN_POWER_H

#define PWR_PANEL_W 496.0
#define PWR_PANEL_H 116.0

#define PWR_COUNT 5

static int g_pwr_sel = 2;         /* 0=Poweroff, 1=Reboot, 2=Suspend, 3=Lock, 4=Logout */
static int g_pwr_confirm = -1;    /* -1=menu, 0/1/4=awaiting confirmation */
static int g_pwr_confirm_sel = 1; /* 0=Cancel, 1=Confirm action */

static const char *const PWR_ICOS[PWR_COUNT]  = { "\uf011", "\uf021", "\U000f0f65", "\uf023", "\uf08b" };
static const char *const PWR_NAMES[PWR_COUNT] = { "Poweroff", "Reboot", "Suspend", "Lock", "Logout" };
static const char *const PWR_KEYS[PWR_COUNT]  = { "p", "r", "s", "l", "e" };
static const char *const PWR_PROMPTS[PWR_COUNT] = {
    "Poweroff system now?",
    "Reboot system now?",
    "",
    "",
    "Exit compositor now?",
};

static void pwr_on_open(void) {
    g_pwr_confirm = -1;
    g_pwr_confirm_sel = 1;
    if (g_pwr_sel < 0 || g_pwr_sel >= PWR_COUNT) g_pwr_sel = 2;
}

static void pwr_exec(int idx) {
    ln_close();
    switch (idx) {
    case 0:
        spawn_cmd(
            "if command -v doas >/dev/null 2>&1 && doas -n /sbin/poweroff 2>/dev/null; then :; "
            "else exec underterm -e su -c /sbin/poweroff; fi"
        );
        break;
    case 1:
        spawn_cmd(
            "if command -v doas >/dev/null 2>&1 && doas -n /sbin/reboot 2>/dev/null; then :; "
            "else exec underterm -e su -c /sbin/reboot; fi"
        );
        break;
    case 2:
        spawn_cmd(
            "if command -v fioren-lock >/dev/null 2>&1; then "
            "if ! pgrep -x fioren-lock >/dev/null 2>&1; then "
            "setsid fioren-lock </dev/null >/dev/null 2>&1 & "
            "i=0; while [ \"$i\" -lt 15 ]; do pgrep -x fioren-lock >/dev/null 2>&1 && break; sleep 0.05; i=$((i+1)); done; "
            "sleep 0.25; "
            "fi; "
            "pkill -USR1 -x fioren-lock 2>/dev/null || true; "
            "sleep 0.15; "
            "fi; "
            "if command -v doas >/dev/null 2>&1 && doas -n /usr/local/sbin/fioren-suspend 2>/dev/null; then :; "
            "elif [ -w /sys/power/state ]; then "
            "chg=\"$(head -n 1 /etc/fioren-charge-limit 2>/dev/null | tr -d ' \\r\\n' || true)\"; "
            "case \"$chg\" in [2-9][0-9]|100) ;; *) chg=80 ;; esac; "
            "for th in /sys/class/power_supply/*/charge_control_end_threshold; do [ -w \"$th\" ] && printf '%s\\n' \"$chg\" > \"$th\" 2>/dev/null || true; done; "
            "kl=''; kv=''; "
            "for f in /sys/class/leds/*kbd_backlight/brightness; do [ -r \"$f\" ] && kl=\"$f\" && kv=\"$(cat \"$f\" 2>/dev/null)\" && break; done; "
            "sync && echo mem > /sys/power/state; "
            "sleep 2.0; "
            "for th in /sys/class/power_supply/*/charge_control_end_threshold; do [ -w \"$th\" ] && printf '%s\\n' \"$chg\" > \"$th\" 2>/dev/null || true; done; "
            "if [ -n \"$kl\" ] && [ -n \"$kv\" ] && [ -w \"$kl\" ]; then "
            "if [ \"$kv\" != \"0\" ]; then printf '0\\n' > \"$kl\" 2>/dev/null || true; sleep 0.5; fi; "
            "printf '%s\\n' \"$kv\" > \"$kl\" 2>/dev/null || true; "
            "elif [ -x /usr/local/bin/fioren-hwctl ]; then /usr/local/bin/fioren-hwctl -q kbd restore || true; fi; "
            "pkill -HUP -x fioren-numpad 2>/dev/null || true; "
            "else exec underterm -e su -c 'sync && echo mem > /sys/power/state'; fi"
        );
        break;
    case 3:
        spawn_cmd(
            "if command -v fioren-lock >/dev/null 2>&1 && ! pgrep -x fioren-lock >/dev/null 2>&1; then "
            "setsid fioren-lock </dev/null >/dev/null 2>&1 & fi"
        );
        break;
    case 4:
        spawn_cmd("progressivectl quit");
        break;
    default:
        break;
    }
}

static void pwr_activate(int idx) {
    if (idx < 0 || idx >= PWR_COUNT) return;
    g_pwr_sel = idx;
    if (idx == 2 || idx == 3) {
        pwr_exec(idx);
    } else {
        g_pwr_confirm = idx;
        g_pwr_confirm_sel = 1;
        g_dirty = true;
    }
}

static void pwr_handle_keysym(xkb_keysym_t sym) {
    if (g_pwr_confirm >= 0) {
        if (sym == XKB_KEY_Left || sym == XKB_KEY_Right ||
            sym == XKB_KEY_h || sym == XKB_KEY_l ||
            sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
            g_pwr_confirm_sel = !g_pwr_confirm_sel;
            g_dirty = true;
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) {
            if (g_pwr_confirm_sel == 1) pwr_exec(g_pwr_confirm);
            else { g_pwr_confirm = -1; g_dirty = true; }
        } else if (sym == XKB_KEY_y || sym == XKB_KEY_Y) {
            pwr_exec(g_pwr_confirm);
        } else if (sym == XKB_KEY_n || sym == XKB_KEY_N ||
                   sym == XKB_KEY_BackSpace) {
            g_pwr_confirm = -1;
            g_dirty = true;
        }
        return;
    }

    if (sym == XKB_KEY_Left || sym == XKB_KEY_h || sym == XKB_KEY_Up || sym == XKB_KEY_k) {
        g_pwr_sel = (g_pwr_sel + PWR_COUNT - 1) % PWR_COUNT;
        g_dirty = true;
    } else if (sym == XKB_KEY_Right || sym == XKB_KEY_Down || sym == XKB_KEY_j) {
        g_pwr_sel = (g_pwr_sel + 1) % PWR_COUNT;
        g_dirty = true;
    } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) {
        pwr_activate(g_pwr_sel);
    } else if (sym == XKB_KEY_p || sym == XKB_KEY_P) {
        pwr_activate(0);
    } else if (sym == XKB_KEY_r || sym == XKB_KEY_R) {
        pwr_activate(1);
    } else if (sym == XKB_KEY_s || sym == XKB_KEY_S) {
        pwr_activate(2);
    } else if (sym == XKB_KEY_l || sym == XKB_KEY_L) {
        pwr_activate(3);
    } else if (sym == XKB_KEY_e || sym == XKB_KEY_E) {
        pwr_activate(4);
    }
}

static void pwr_format_meta(char *out, size_t cap) {
    char up[32] = "";
    FILE *fp = fopen("/proc/uptime", "r");
    if (fp) {
        double secs = 0.0;
        if (fscanf(fp, "%lf", &secs) == 1 && secs >= 0.0) {
            unsigned long mins = (unsigned long)(secs / 60.0);
            unsigned long hrs = mins / 60;
            mins %= 60;
            if (hrs > 0) snprintf(up, sizeof(up), "up %luh %lum", hrs, mins);
            else snprintf(up, sizeof(up), "up %lum", mins);
        }
        fclose(fp);
    }
    if (g_bat.present && up[0])
        snprintf(out, cap, "%s  \xc2\xb7  %d%%", up, g_bat.cap);
    else if (g_bat.present)
        snprintf(out, cap, "%d%%", g_bat.cap);
    else if (up[0])
        snprintf(out, cap, "%s", up);
    else
        out[0] = 0;
}

static void draw_pwr_txt_r(cairo_t *cr, const char *s, const char *fam, PangoWeight w,
                           double px, double rx, double cy, Color c) {
    PangoLayout *l = make_layout(cr, s, fam, w, px, NULL, NULL);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    set_color(cr, c);
    cairo_move_to(cr, rx - ((double)ink.x + ink.width) / PANGO_SCALE,
                  cy - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void draw_power_body(cairo_t *cr, double x, double y, double w, double h, double a) {
    if (a <= 0.01) return;
    double px = x + 16.0;
    double py = y + 12.0;
    double iw = w - 32.0;
    Color acc = g_pal.color12;
    Color on_acc = g_pal.color0;

    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, x + 14.0, y, w - 28.0, 1.0);
    cairo_fill(cr);

    draw_ln_text_l(cr, "Power", g_cfg.font_serif, PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC,
                   14.0, px, py, with_alpha(g_pal.fg, a));

    char meta[64];
    pwr_format_meta(meta, sizeof(meta));
    if (meta[0]) {
        draw_pwr_txt_r(cr, meta, g_cfg.font_main, PANGO_WEIGHT_NORMAL, 8.3,
                       x + w - 16.0, py, with_alpha(g_pal.fg, 0.70 * a));
    }

    if (g_pwr_confirm < 0) {
        double gap = 8.0;
        double cw = (iw - gap * (PWR_COUNT - 1)) / (double)PWR_COUNT;
        double ch = 72.0;
        double cy0 = y + 30.0;

        for (int i = 0; i < PWR_COUNT; i++) {
            double cx = px + i * (cw + gap);
            bool act = (i == g_pwr_sel);
            rounded_rect(cr, cx, cy0, cw, ch, 4.0);
            if (act) {
                set_color(cr, with_alpha(acc, a));
                cairo_fill(cr);
            } else {
                set_color(cr, with_alpha(g_pal.fg, 0.16 * a));
                cairo_set_line_width(cr, 0.9);
                cairo_stroke(cr);
            }

            draw_ln_text_c(cr, PWR_ICOS[i], g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                           15.5, cx + cw * 0.5, cy0 + 23.0,
                           act ? with_alpha(on_acc, a) : with_alpha(g_pal.fg, 0.86 * a));
            draw_ln_text_c(cr, PWR_NAMES[i], g_cfg.font_main,
                           act ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                           9.2, cx + cw * 0.5, cy0 + 44.5,
                           act ? with_alpha(on_acc, a) : with_alpha(g_pal.fg, 0.86 * a));
            draw_ln_text_c(cr, PWR_KEYS[i], g_cfg.font_main, PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_NORMAL,
                           8.4, cx + cw * 0.5, cy0 + 59.5,
                           act ? with_alpha(on_acc, 0.80 * a) : with_alpha(g_pal.fg, 0.70 * a));

            if (a > 0.5 && g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ cx, cy0, cw, ch, HIT_PWR_CARD, i };
        }
    } else {
        int idx = g_pwr_confirm;
        double cy0 = y + 30.0;
        double ch = 72.0;

        rounded_rect(cr, px, cy0, iw, ch, 4.0);
        set_color(cr, with_alpha(acc, 0.62 * a));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        rounded_rect(cr, px + 1.0, cy0 + 14.0, 2.5, ch - 28.0, 1.2);
        set_color(cr, with_alpha(acc, a));
        cairo_fill(cr);

        draw_ln_text_l(cr, "\uf071", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       13.0, px + 16.0, cy0 + 26.0, with_alpha(acc, a));
        draw_ln_text_l(cr, PWR_PROMPTS[idx], g_cfg.font_main, PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_NORMAL,
                       10.0, px + 36.0, cy0 + 26.0, with_alpha(g_pal.fg, a));
        draw_ln_text_l(cr, "Open windows will be closed.", g_cfg.font_main, PANGO_WEIGHT_NORMAL,
                       PANGO_STYLE_NORMAL, 8.4, px + 36.0, cy0 + 46.0, with_alpha(g_pal.fg, 0.74 * a));

        double bw = 78.0, bh = 25.0, by = cy0 + 23.5;
        double bx2 = x + w - 16.0 - 12.0 - bw;
        double bx1 = bx2 - 8.0 - 66.0;
        bool cancel_act = (g_pwr_confirm_sel == 0);
        bool ok_act = !cancel_act;

        if (cancel_act) {
            rounded_rect(cr, bx1, by, 66.0, bh, 2.0);
            set_color(cr, with_alpha(acc, a));
            cairo_fill(cr);
        }
        draw_ln_text_c(cr, "Cancel", g_cfg.font_main,
                       cancel_act ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                       8.6, bx1 + 33.0, by + bh * 0.5,
                       cancel_act ? with_alpha(on_acc, a) : with_alpha(g_pal.fg, 0.80 * a));

        if (ok_act) {
            rounded_rect(cr, bx2, by, bw, bh, 2.0);
            set_color(cr, with_alpha(acc, a));
            cairo_fill(cr);
        }
        draw_ln_text_c(cr, PWR_NAMES[idx], g_cfg.font_main,
                       ok_act ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                       8.6, bx2 + bw * 0.5, by + bh * 0.5,
                       ok_act ? with_alpha(on_acc, a) : with_alpha(g_pal.fg, 0.80 * a));

        if (a > 0.5) {
            if (g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ bx1, by, 66.0, bh, HIT_PWR_CANCEL, 0 };
            if (g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ bx2, by, bw, bh, HIT_PWR_CONFIRM, idx };
        }
    }
}

#endif
