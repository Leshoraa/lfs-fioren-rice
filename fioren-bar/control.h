#ifndef FIOREN_CONTROL_H
#define FIOREN_CONTROL_H

#define CC_PANEL_W 648.0
#define CC_PANEL_H 342.0
#define CC_MAX_GROUPS 24

typedef struct {
    char app[48];
    int first_idx;          /* newest index in g_nt_hist */
    int count;
    int max_urgency;
} CcNotifGroup;

#define CC_BT_STATE_FILE      "/etc/fioren-bluetooth"
#define CC_CPU_BOOST_FILE     "/sys/devices/system/cpu/cpufreq/boost"
#define CC_SPLIT_ANIM_OPEN    0.22
#define CC_SPLIT_ANIM_HOLD    1.45
#define CC_SPLIT_ANIM_CLOSE   0.26
#define CC_CHG_STATE_FILE     "/etc/fioren-charge-limit"
#define CC_CHG_LEGACY_FILE    "/etc/asus-battery-charge-threshold"
#define CC_CHG_SOAK_SEC       7200

static void cc_soak_file_path(char *out, size_t cap) {
    bar_runtime_path("fioren-charge-soak", out, cap);
}

/* g_cc_3d_mode, g_cc_expanded_app, g_cc_drag_slider, g_cc_ngroups
 * are declared in launcher.h / fioren-bar.c before this header is included. */
static bool g_cc_bt_present = false;
static bool g_cc_bt_on = false;
static char g_cc_bt_rfkill[160] = "";
static bool g_cc_boost_present = false;
static bool g_cc_boost_on = false;
static int g_cc_split_active = 0;   /* 0 = 50/50 split, 1 = DND expanded, 2 = Boost expanded */
static double g_cc_split_t0 = 0.0;
static bool g_cc_chg_present = false;
static int g_cc_chg_limit = 80;
static char g_cc_chg_path[256] = "";
static char g_cc_chg_bat_dir[200] = "";
static int64_t g_cc_chg_soak_rem = -1;
static char g_cc_wifi_ssid[64] = "";
static double g_cc_state_ts = 0.0;

static double g_cc_slider_x = 0.0;
static double g_cc_slider_w = 280.0;
static double g_cc_panel_x = 0.0;
static double g_cc_panel_w = CC_PANEL_W;

#define CC_MAX_BODY_EXP 32
#define CC_BODY_ANIM_DUR 0.22
#define CC_GRP_ANIM_DUR  0.24

typedef struct {
    uint32_t id;
    bool want;
    double prog, from, t0;
    bool anim;
} CcBodyAnim;

static CcBodyAnim g_cc_body_exp[CC_MAX_BODY_EXP];
static int g_cc_nbody_exp = 0;
static char g_cc_grp_shown[48] = "";
static double g_cc_grp_prog = 0.0;
static double g_cc_grp_from = 0.0;
static double g_cc_grp_t0 = 0.0;
static bool g_cc_grp_anim = false;
static double g_cc_scroll_y = 0.0;
static double g_cc_scroll_target = 0.0;
static double g_cc_scroll_max = 0.0;
static double g_cc_scroll_last_ts = 0.0;

static void cc_scroll_reset(void) {
    g_cc_scroll_y = 0.0;
    g_cc_scroll_target = 0.0;
    g_cc_scroll_max = 0.0;
    g_cc_scroll_last_ts = anim_now_sec();
}

static void cc_scroll_by(double dy) {
    if (g_cc_scroll_max <= 0.5) {
        g_cc_scroll_target = 0.0;
        return;
    }
    double nt = g_cc_scroll_target + dy;
    if (nt < 0.0) nt = 0.0;
    if (nt > g_cc_scroll_max) nt = g_cc_scroll_max;
    if (fabs(nt - g_cc_scroll_target) > 0.01) {
        g_cc_scroll_target = nt;
        if (g_cc_scroll_last_ts <= 0.0) g_cc_scroll_last_ts = anim_now_sec();
        g_dirty = true;
    }
}

static double cc_body_prog(uint32_t id) {
    for (int i = 0; i < g_cc_nbody_exp; i++) {
        if (g_cc_body_exp[i].id == id) return g_cc_body_exp[i].prog;
    }
    return 0.0;
}

static void cc_toggle_body_expand(uint32_t id) {
    double now = anim_now_sec();
    for (int i = 0; i < g_cc_nbody_exp; i++) {
        if (g_cc_body_exp[i].id == id) {
            g_cc_body_exp[i].want = !g_cc_body_exp[i].want;
            g_cc_body_exp[i].from = g_cc_body_exp[i].prog;
            g_cc_body_exp[i].t0 = now;
            g_cc_body_exp[i].anim = true;
            g_dirty = true;
            return;
        }
    }
    int slot = -1;
    if (g_cc_nbody_exp < CC_MAX_BODY_EXP) {
        slot = g_cc_nbody_exp++;
    } else {
        for (int i = 0; i < g_cc_nbody_exp; i++) {
            if (!g_cc_body_exp[i].want && !g_cc_body_exp[i].anim) { slot = i; break; }
        }
        if (slot < 0) slot = 0;
    }
    g_cc_body_exp[slot] = (CcBodyAnim){ .id = id, .want = true, .prog = 0.0, .from = 0.0, .t0 = now, .anim = true };
    g_dirty = true;
}

static void cc_collapse_group(void) {
    if (!g_cc_expanded_app[0]) return;
    snprintf(g_cc_grp_shown, sizeof(g_cc_grp_shown), "%s", g_cc_expanded_app);
    g_cc_expanded_app[0] = 0;
    g_cc_grp_from = g_cc_grp_prog;
    g_cc_grp_t0 = anim_now_sec();
    g_cc_grp_anim = true;
    cc_scroll_reset();
    g_dirty = true;
}

static void cc_reset_notif_anims(void) {
    g_cc_expanded_app[0] = 0;
    g_cc_grp_shown[0] = 0;
    g_cc_grp_prog = 0.0;
    g_cc_grp_anim = false;
    g_cc_nbody_exp = 0;
    cc_scroll_reset();
}

static void cc_tick_notif_anims(double now) {
    if (!isfinite(g_cc_scroll_y)) g_cc_scroll_y = 0.0;
    if (!isfinite(g_cc_scroll_target)) g_cc_scroll_target = 0.0;
    if (g_cc_scroll_last_ts <= 0.0) g_cc_scroll_last_ts = now;
    double sdt = now - g_cc_scroll_last_ts;
    g_cc_scroll_last_ts = now;
    if (sdt > 0.05) sdt = 0.05;
    if (sdt > 0.0) {
        double diff = g_cc_scroll_target - g_cc_scroll_y;
        if (fabs(diff) >= 0.25) {
            double k = 1.0 - exp(-sdt * 18.0);
            g_cc_scroll_y += diff * k;
            if (fabs(g_cc_scroll_target - g_cc_scroll_y) < 0.25)
                g_cc_scroll_y = g_cc_scroll_target;
        } else {
            g_cc_scroll_y = g_cc_scroll_target;
        }
    }
    if (g_cc_grp_anim) {
        double target = g_cc_expanded_app[0] ? 1.0 : 0.0;
        double t = (now - g_cc_grp_t0) / CC_GRP_ANIM_DUR;
        if (t >= 1.0) {
            g_cc_grp_prog = target;
            g_cc_grp_anim = false;
            if (!g_cc_expanded_app[0]) g_cc_grp_shown[0] = 0;
        } else if (t > 0.0) {
            g_cc_grp_prog = g_cc_grp_from + (target - g_cc_grp_from) * ease_in_out_quad(t);
        }
    }
    for (int i = 0; i < g_cc_nbody_exp; i++) {
        if (!g_cc_body_exp[i].anim) continue;
        double target = g_cc_body_exp[i].want ? 1.0 : 0.0;
        double t = (now - g_cc_body_exp[i].t0) / CC_BODY_ANIM_DUR;
        if (t >= 1.0) {
            g_cc_body_exp[i].prog = target;
            g_cc_body_exp[i].anim = false;
        } else if (t > 0.0) {
            g_cc_body_exp[i].prog = g_cc_body_exp[i].from + (target - g_cc_body_exp[i].from) * ease_in_out_quad(t);
        }
    }
}

static CcNotifGroup g_cc_groups[CC_MAX_GROUPS];

static void cc_refresh_bt(void) {
    g_cc_bt_present = false;
    g_cc_bt_on = false;
    g_cc_bt_rfkill[0] = 0;

    DIR *d = opendir("/sys/class/rfkill");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            char tp[256], tv[32];
            snprintf(tp, sizeof(tp), "/sys/class/rfkill/%.64s/type", de->d_name);
            if (!read_small_file(tp, tv, sizeof(tv)) || strcmp(tv, "bluetooth") != 0)
                continue;
            snprintf(g_cc_bt_rfkill, sizeof(g_cc_bt_rfkill), "/sys/class/rfkill/%.64s/soft", de->d_name);
            char sv[16];
            if (read_small_file(g_cc_bt_rfkill, sv, sizeof(sv))) {
                g_cc_bt_present = true;
                g_cc_bt_on = (atoi(sv) == 0);
            }
            break;
        }
        closedir(d);
    }
    if (!g_cc_bt_present && access("/sys/class/bluetooth/hci0", F_OK) == 0)
        g_cc_bt_present = true;
}

/* Portable battery charge threshold detection across BAT0/BAT1/BATT sysfs nodes. */
static void cc_refresh_charge(void) {
    g_cc_chg_present = false;
    g_cc_chg_path[0] = 0;
    g_cc_chg_bat_dir[0] = 0;

    DIR *d = opendir("/sys/class/power_supply");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            if (strncmp(de->d_name, "BAT", 3) != 0) continue;
            char tp[256], v[16];
            snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.64s/charge_control_end_threshold", de->d_name);
            if (read_small_file(tp, v, sizeof(v))) {
                snprintf(g_cc_chg_bat_dir, sizeof(g_cc_chg_bat_dir), "/sys/class/power_supply/%.64s", de->d_name);
                snprintf(g_cc_chg_path, sizeof(g_cc_chg_path), "%s", tp);
                int th = atoi(v);
                g_cc_chg_limit = (th >= 95) ? 100 : 80;
                g_cc_chg_present = true;
                break;
            }
        }
        closedir(d);
    }
}

static void cc_write_charge_val(int val) {
    val = (val >= 95) ? 100 : 80;
    if (g_cc_chg_path[0]) {
        FILE *f = fopen(g_cc_chg_path, "w");
        if (f) { fprintf(f, "%d\n", val); fclose(f); }
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", val);
    state_save_str(CC_CHG_STATE_FILE, buf);
    if (access(CC_CHG_LEGACY_FILE, W_OK) == 0)
        state_save_str(CC_CHG_LEGACY_FILE, buf);
    if (val == 80) {
        char sp[256];
        cc_soak_file_path(sp, sizeof(sp));
        unlink(sp);
        g_cc_chg_soak_rem = -1;
    }
    g_cc_chg_limit = val;
}

static void cc_restore_charge_limit(void) {
    cc_refresh_charge();
    if (!g_cc_chg_present) return;
    char v[16] = "";
    int want = 80;
    if (read_small_file(CC_CHG_STATE_FILE, v, sizeof(v)) && v[0])
        want = (atoi(v) >= 95) ? 100 : 80;
    else if (read_small_file(CC_CHG_LEGACY_FILE, v, sizeof(v)) && v[0])
        want = (atoi(v) >= 95) ? 100 : 80;
    FILE *f = fopen(g_cc_chg_path, "w");
    if (f) { fprintf(f, "%d\n", want); fclose(f); }
    g_cc_chg_limit = want;
}

/* Auto-revert 100% -> 80% after 2h (7200s) soaking at >= 99% on AC (matches Arch/LFS rule). */
static void cc_tick_charge_soak(void) {
    if (!g_cc_chg_present || !g_cc_chg_bat_dir[0]) return;
    char soak_path[256];
    cc_soak_file_path(soak_path, sizeof(soak_path));
    if (g_cc_chg_limit != 100) {
        if (g_cc_chg_soak_rem >= 0) {
            unlink(soak_path);
            g_cc_chg_soak_rem = -1;
        }
        return;
    }
    char cp[256], sp[256], cv[16] = "", sv[32] = "";
    snprintf(cp, sizeof(cp), "%s/capacity", g_cc_chg_bat_dir);
    snprintf(sp, sizeof(sp), "%s/status", g_cc_chg_bat_dir);
    int cap = read_small_file(cp, cv, sizeof(cv)) ? atoi(cv) : 0;
    bool on_ac = read_small_file(sp, sv, sizeof(sv)) && strcmp(sv, "Discharging") != 0;
    if (cap >= 99 && on_ac) {
        int64_t now = (int64_t)time(NULL);
        int64_t start = now;
        char tv[32] = "";
        if (read_small_file(soak_path, tv, sizeof(tv)) && tv[0]) {
            start = strtoll(tv, NULL, 10);
            if (start <= 0 || start > now) start = now;
        } else {
            int fd = open(soak_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd >= 0) {
                char line[32];
                int ln = snprintf(line, sizeof(line), "%lld\n", (long long)now);
                if (ln > 0) {
                    ssize_t ign = write(fd, line, (size_t)ln);
                    (void)ign;
                }
                close(fd);
            }
        }
        int64_t rem = (int64_t)CC_CHG_SOAK_SEC - (now - start);
        if (rem <= 0) {
            cc_write_charge_val(80);
            g_dirty = true;
        } else {
            g_cc_chg_soak_rem = rem;
        }
    } else {
        if (g_cc_chg_soak_rem >= 0) {
            unlink(soak_path);
            g_cc_chg_soak_rem = -1;
        }
    }
}

static bool cc_apply_bt_state(bool on) {
    if (!g_cc_bt_rfkill[0]) cc_refresh_bt();
    if (g_cc_bt_rfkill[0]) {
        int fd = open(g_cc_bt_rfkill, O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            const char c = on ? '0' : '1';
            ssize_t wr = write(fd, &c, 1);
            close(fd);
            if (wr == 1) {
                char sv[16] = "";
                if (read_small_file(g_cc_bt_rfkill, sv, sizeof(sv))) {
                    g_cc_bt_on = (atoi(sv) == 0);
                    return (g_cc_bt_on == on);
                }
                g_cc_bt_on = on;
                return true;
            }
        }
    }
    /* Fallback to asynchronous non-shell helper so bluetoothctl/rfkill can never stall the bar UI. */
    if (access("/usr/sbin/rfkill", X_OK) == 0) {
        char *const argv[] = { "/usr/sbin/rfkill", on ? "unblock" : "block", "bluetooth", NULL };
        spawn_argv_detached(argv);
        g_cc_bt_on = on;
        return true;
    } else if (access("/usr/bin/rfkill", X_OK) == 0) {
        char *const argv[] = { "/usr/bin/rfkill", on ? "unblock" : "block", "bluetooth", NULL };
        spawn_argv_detached(argv);
        g_cc_bt_on = on;
        return true;
    }
    if (access("/usr/bin/bluetoothctl", X_OK) == 0) {
        char *const argv[] = { "/usr/bin/bluetoothctl", "power", on ? "on" : "off", NULL };
        spawn_argv_detached(argv);
        g_cc_bt_on = on;
        return true;
    }
    return false;
}

static void cc_restore_bt(void) {
    cc_refresh_bt();
    if (!g_cc_bt_present) return;
    char v[16] = "";
    if (!read_small_file(CC_BT_STATE_FILE, v, sizeof(v)) || !v[0]) return;
    bool want_on = (strcmp(v, "on") == 0 || strcmp(v, "1") == 0);
    if (want_on != g_cc_bt_on)
        cc_apply_bt_state(want_on);
}

static bool cc_valid_ifname(const char *s) {
    if (!s || !s[0] || strlen(s) > 32) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (!isalnum(*p) && *p != '_' && *p != '-' && *p != '.')
            return false;
    }
    return true;
}

static void cc_refresh_ssid(void) {
    g_cc_wifi_ssid[0] = 0;
    if (g_net.type == 2) {
        snprintf(g_cc_wifi_ssid, sizeof(g_cc_wifi_ssid), "Ethernet");
        return;
    }
    if (g_net.type != 1 || !cc_valid_ifname(g_net.ifname)) {
        snprintf(g_cc_wifi_ssid, sizeof(g_cc_wifi_ssid), "Offline");
        return;
    }
    const char *iw_bin = access("/usr/sbin/iw", X_OK) == 0 ? "/usr/sbin/iw"
                       : (access("/usr/bin/iw", X_OK) == 0 ? "/usr/bin/iw" : NULL);
    if (iw_bin) {
        char out[1024];
        char *const argv[] = { (char *)iw_bin, "dev", g_net.ifname, "link", NULL };
        if (run_cmd_capture_timeout(argv, out, sizeof(out), 120)) {
            char *p = strstr(out, "SSID: ");
            if (p) {
                p += 6;
                char *nl = strpbrk(p, "\r\n");
                if (nl) *nl = 0;
                snprintf(g_cc_wifi_ssid, sizeof(g_cc_wifi_ssid), "%.63s", p);
            }
        }
    }
    if (!g_cc_wifi_ssid[0])
        snprintf(g_cc_wifi_ssid, sizeof(g_cc_wifi_ssid), "Connected");
}

static void cc_refresh_state(bool force) {
    double now = anim_now_sec();
    if (!force && now - g_cc_state_ts < 2.0) return;
    g_cc_state_ts = now;
    if (force)
        update_sound();
    cc_refresh_bt();
    cc_refresh_boost();
    cc_refresh_charge();
    if (force || !g_cc_wifi_ssid[0] || g_net.type != 1)
        cc_refresh_ssid();
}

static void cc_refresh_boost(void) {
    char v[16];
    if (read_small_file(CC_CPU_BOOST_FILE, v, sizeof(v))) {
        g_cc_boost_present = true;
        g_cc_boost_on = (atoi(v) != 0);
    } else {
        g_cc_boost_present = false;
        g_cc_boost_on = false;
    }
}

static void cc_split_trigger(int which) {
    g_cc_split_active = which;
    g_cc_split_t0 = anim_now_sec();
    g_dirty = true;
}

static double cc_split_progress(double now) {
    if (g_cc_split_active == 0) return 0.0;
    double dt = now - g_cc_split_t0;
    if (dt < 0.0) return 0.0;
    double total = CC_SPLIT_ANIM_OPEN + CC_SPLIT_ANIM_HOLD + CC_SPLIT_ANIM_CLOSE;
    if (dt >= total) {
        g_cc_split_active = 0;
        return 0.0;
    }
    if (dt < CC_SPLIT_ANIM_OPEN) {
        double t = dt / CC_SPLIT_ANIM_OPEN;
        double inv = 1.0 - t;
        return 1.0 - inv * inv * inv;
    }
    if (dt < CC_SPLIT_ANIM_OPEN + CC_SPLIT_ANIM_HOLD)
        return 1.0;
    double t = (dt - CC_SPLIT_ANIM_OPEN - CC_SPLIT_ANIM_HOLD) / CC_SPLIT_ANIM_CLOSE;
    return 1.0 - (t * t * (3.0 - 2.0 * t));
}

static bool cc_split_needs_frame(void) {
    bool active = false;
    if (!g_ln_open || g_ln_mode != 4) {
        g_cc_split_active = 0;
        g_cc_grp_anim = false;
        for (int i = 0; i < g_cc_nbody_exp; i++) g_cc_body_exp[i].anim = false;
        return false;
    }
    double now = anim_now_sec();
    if (g_cc_split_active != 0) {
        double dt = now - g_cc_split_t0;
        double hold_end = CC_SPLIT_ANIM_OPEN + CC_SPLIT_ANIM_HOLD;
        double total = hold_end + CC_SPLIT_ANIM_CLOSE;
        if (dt >= total) {
            g_cc_split_active = 0;
            g_dirty = true;
        } else if (dt < CC_SPLIT_ANIM_OPEN || dt >= hold_end) {
            /* Only request VSync frames during the open/close ramps, not the static hold plateau. */
            active = true;
        }
    }
    if (g_cc_grp_anim) active = true;
    if (fabs(g_cc_scroll_target - g_cc_scroll_y) >= 0.25) active = true;
    for (int i = 0; i < g_cc_nbody_exp; i++) {
        if (g_cc_body_exp[i].anim) { active = true; break; }
    }
    return active;
}

static int cc_split_poll_ms(void) {
    if (!g_ln_open || g_ln_mode != 4 || g_cc_split_active == 0) return 60000;
    double dt = anim_now_sec() - g_cc_split_t0;
    double hold_end = CC_SPLIT_ANIM_OPEN + CC_SPLIT_ANIM_HOLD;
    double total = hold_end + CC_SPLIT_ANIM_CLOSE;
    if (dt >= total) return 60000;
    if (dt >= CC_SPLIT_ANIM_OPEN && dt < hold_end) {
        int ms = (int)ceil((hold_end - dt) * 1000.0);
        return ms < 16 ? 16 : ms;
    }
    return 16;
}

static void cc_toggle_boost(void) {
    cc_refresh_boost();
    if (!g_cc_boost_present) return;
    bool next = !g_cc_boost_on;
    FILE *f = fopen(CC_CPU_BOOST_FILE, "w");
    if (f) {
        fprintf(f, "%d\n", next ? 1 : 0);
        fclose(f);
        g_cc_boost_on = next;
    } else {
        fprintf(stderr, "fioren-bar: cannot write %s: %s\n", CC_CPU_BOOST_FILE, strerror(errno));
    }
    cc_split_trigger(2);
    g_dirty = true;
}

static void cc_on_open(void) {
    g_cc_drag_slider = -1;
    g_cc_split_active = 0;
    cc_scroll_reset();
    cc_refresh_state(true);
}

static void cc_toggle_bt(void) {
    if (!g_cc_bt_present) return;
    bool next = !g_cc_bt_on;
    if (cc_apply_bt_state(next))
        state_save_str(CC_BT_STATE_FILE, next ? "on" : "off");
    g_cc_state_ts = anim_now_sec();
    g_dirty = true;
}

static void cc_toggle_charge(void) {
    if (!g_cc_chg_present) return;
    int next = (g_cc_chg_limit == 80) ? 100 : 80;
    cc_write_charge_val(next);
    g_dirty = true;
}

static void cc_toggle_mode_3d(void) {
    ipc_send_cmd("mode toggle\n");
    g_cc_3d_mode = !g_cc_3d_mode;
    g_dirty = true;
}

static void cc_apply_slider_x(int which, double ptr_x) {
    double w = g_cc_slider_w > 1.0 ? g_cc_slider_w : 280.0;
    double frac = (ptr_x - g_cc_slider_x) / w;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    int pct = (int)lround(frac * 100.0);
    if (which == 0) set_sound_vol_pct(pct);
    else if (which == 1) set_mic_vol_pct(pct);
    else if (which == 2) set_backlight_pct(pct);
}

static void cc_expand_group(int gidx) {
    if (gidx >= 0 && gidx < g_cc_ngroups) {
        snprintf(g_cc_expanded_app, sizeof(g_cc_expanded_app), "%s", g_cc_groups[gidx].app);
        snprintf(g_cc_grp_shown, sizeof(g_cc_grp_shown), "%s", g_cc_groups[gidx].app);
        g_cc_grp_from = g_cc_grp_prog;
        g_cc_grp_t0 = anim_now_sec();
        g_cc_grp_anim = true;
        cc_scroll_reset();
        g_dirty = true;
    }
}

static bool cc_is_notif_col(double x) {
    return x >= g_cc_panel_x + g_cc_panel_w * (310.0 / CC_PANEL_W);
}

static void cc_transform_coords(double px, double sc) {
    g_cc_panel_x  = px + g_cc_panel_x * sc;
    g_cc_panel_w  *= sc;
    g_cc_slider_x = px + g_cc_slider_x * sc;
    g_cc_slider_w *= sc;
}

static void cc_build_groups(void) {
    g_cc_ngroups = 0;
    for (int i = 0; i < g_nt_nhist; i++) {
        const char *app = g_nt_hist[i].app[0] ? g_nt_hist[i].app : g_cfg.notify_app_fallback;
        int found = -1;
        for (int g = 0; g < g_cc_ngroups; g++) {
            if (!strcasecmp(g_cc_groups[g].app, app)) { found = g; break; }
        }
        if (found >= 0) {
            g_cc_groups[found].count++;
            if (g_nt_hist[i].urgency > g_cc_groups[found].max_urgency)
                g_cc_groups[found].max_urgency = g_nt_hist[i].urgency;
        } else if (g_cc_ngroups < CC_MAX_GROUPS) {
            CcNotifGroup *ng = &g_cc_groups[g_cc_ngroups++];
            snprintf(ng->app, sizeof(ng->app), "%.47s", app);
            ng->first_idx = i;
            ng->count = 1;
            ng->max_urgency = g_nt_hist[i].urgency;
        }
    }
    if (g_cc_expanded_app[0]) {
        bool still = false;
        for (int g = 0; g < g_cc_ngroups; g++) {
            if (!strcasecmp(g_cc_groups[g].app, g_cc_expanded_app) && g_cc_groups[g].count > 1) {
                still = true;
                break;
            }
        }
        if (!still) cc_collapse_group();
    }
}

static void cc_fmt_age(int64_t ts, char *out, size_t cap) {
    int64_t d = (int64_t)time(NULL) - ts;
    if (d < 60) snprintf(out, cap, "now");
    else if (d < 3600) snprintf(out, cap, "%lldm", (long long)(d / 60));
    else if (d < 86400) snprintf(out, cap, "%lldh", (long long)(d / 3600));
    else snprintf(out, cap, "%lldd", (long long)(d / 86400));
}

static const char *cc_app_icon(const char *app) {
    char lc[48];
    ln_str_lower(app, lc, sizeof(lc));
    if (strstr(lc, "bat")) return "\uf240";
    if (strstr(lc, "net") || strstr(lc, "wifi")) return "\U000f0928";
    if (strstr(lc, "clip") || strstr(lc, "shot") || strstr(lc, "img")) return "\uf03e";
    if (strstr(lc, "blue")) return "\uf293";
    if (strstr(lc, "prof") || strstr(lc, "cpu")) return "\uf0e7";
    return NULL;
}

static int cc_active_profile_idx(void) {
    if (!strcmp(g_prof.name, "quiet") || !strcmp(g_prof.name, "low-power") || !strcmp(g_prof.name, "power"))
        return 0;
    if (!strcmp(g_prof.name, "performance"))
        return 2;
    return 1;
}

/* ---- Rendering (deep OLED g_pal.bg + crisp hairline outlines only) ---- */

static void cc_draw_tile(cairo_t *cr, double x, double y, double w, double h,
                         const char *ico, const char *title, const char *sub,
                         bool active, double a, HitKind hk, int arg) {
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x, y, w, h, hk, arg };
    rounded_rect(cr, x, y, w, h, 4.0);
    if (active) {
        set_color(cr, with_alpha(g_pal.color12, a));
        cairo_fill(cr);
    } else {
        set_color(cr, with_alpha(g_pal.fg, 0.12 * a));
        cairo_set_line_width(cr, 0.85);
        cairo_stroke(cr);
    }
    Color tc = active ? with_alpha(g_pal.color0, a) : with_alpha(g_pal.fg, a);
    Color sc = active ? with_alpha(g_pal.color0, 0.80 * a) : with_alpha(g_pal.fg, 0.70 * a);
    draw_ln_text_c(cr, ico, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   11.4, x + 20.0, y + h * 0.5, tc);
    draw_ln_text_l(cr, title, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   8.9, x + 36.0, y + h * 0.5 - 6.0, tc);
    char sbuf[24];
    truncate_utf8_cp(sub, sbuf, sizeof(sbuf), 15, 13);
    draw_ln_text_l(cr, sbuf, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.0, x + 36.0, y + h * 0.5 + 6.4, sc);
}

static void cc_draw_split_pill(cairo_t *cr, double x, double y, double w, double h,
                               const char *ico, double ico_sz, const char *label,
                               bool active, double expand_p, double a, HitKind hk) {
    if (w < 2.0) return;
    if (w >= 12.0 && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x, y, w, h, hk, 0 };

    double pill_a = a * (w < 28.0 ? (w / 28.0) : 1.0);
    if (pill_a <= 0.01) return;

    cairo_save(cr);
    rounded_rect(cr, x, y, w, h, 4.0);
    if (active) {
        set_color(cr, with_alpha(g_pal.color12, pill_a));
        cairo_fill_preserve(cr);
    } else {
        set_color(cr, with_alpha(g_pal.fg, 0.12 * pill_a));
        cairo_set_line_width(cr, 0.85);
        cairo_stroke_preserve(cr);
    }
    cairo_clip(cr);

    Color tc = active ? with_alpha(g_pal.color0, pill_a) : with_alpha(g_pal.fg, pill_a);
    double ico_rest_cx = x + w * 0.5;
    double ico_exp_cx = x + 22.0;
    double ico_cx = ico_rest_cx + (ico_exp_cx - ico_rest_cx) * expand_p;
    double ico_a = (w < 34.0) ? (w / 34.0) : 1.0;
    draw_ln_text_c(cr, ico, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   ico_sz, ico_cx, y + h * 0.5, with_alpha(tc, tc.a * ico_a));

    if (expand_p > 0.22 && label && label[0]) {
        double ta = (expand_p - 0.22) / 0.55;
        if (ta > 1.0) ta = 1.0;
        draw_ln_text_l(cr, label, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       9.4, x + 38.0, y + h * 0.5, with_alpha(tc, tc.a * ta));
    }
    cairo_restore(cr);
}

static void cc_draw_dnd_boost_slot(cairo_t *cr, double x, double y, double tw, double th, double a) {
    double p = cc_split_progress(anim_now_sec());
    double base_gap = 7.0;
    double half_w = (tw - base_gap) * 0.5;
    double gap = base_gap * (1.0 - p);

    double dnd_x = x, dnd_w = half_w;
    double boost_x = x + half_w + base_gap, boost_w = half_w;
    double dnd_ep = 0.0, boost_ep = 0.0;

    if (g_cc_split_active == 1) {
        dnd_w = half_w + (tw - half_w) * p;
        dnd_x = x;
        boost_w = tw - dnd_w - gap;
        if (boost_w < 0.0) boost_w = 0.0;
        boost_x = x + dnd_w + gap;
        dnd_ep = p;
    } else if (g_cc_split_active == 2) {
        boost_w = half_w + (tw - half_w) * p;
        boost_x = x + tw - boost_w;
        dnd_w = tw - boost_w - gap;
        if (dnd_w < 0.0) dnd_w = 0.0;
        dnd_x = x;
        boost_ep = p;
    }

    cc_draw_split_pill(cr, dnd_x, y, dnd_w, th, "\U000f0f65", 12.6,
                       g_nt_dnd ? "DND On" : "DND Off", g_nt_dnd, dnd_ep, a, HIT_CC_DND);
    cc_draw_split_pill(cr, boost_x, y, boost_w, th, "\uf2db", 12.0,
                       !g_cc_boost_present ? "Boost N/A" : (g_cc_boost_on ? "Boost On" : "Boost Off"),
                       g_cc_boost_present && g_cc_boost_on, boost_ep, a, HIT_CC_BOOST);
}

static void cc_draw_slider(cairo_t *cr, double x, double y, double w,
                           const char *ico, const char *lbl, double frac,
                           const char *val, double a, int slider_id) {
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x - 6.0, y - 5.0, w + 12.0, 36.0, HIT_CC_SLIDER, slider_id };

    draw_ln_text_c(cr, ico, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   10.2, x + 7.0, y + 6.5, with_alpha(g_pal.fg, 0.90 * a));
    draw_ln_text_l(cr, lbl, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.6, x + 22.0, y + 6.5, with_alpha(g_pal.fg, 0.88 * a));
    draw_ln_text_r(cr, val, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   8.3, x + w, y + 6.5, with_alpha(g_pal.fg, 0.90 * a));

    double cy = y + 21.0;
    cairo_new_path(cr);
    cairo_set_line_width(cr, 1.4);
    set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
    cairo_move_to(cr, x, cy);
    cairo_line_to(cr, x + w, cy);
    cairo_stroke(cr);

    for (int t = 1; t <= 3; t++) {
        double tx = x + w * (t * 0.25);
        cairo_rectangle(cr, tx - 0.5, cy - 3.0, 1.0, 6.0);
        set_color(cr, with_alpha(g_pal.fg, 0.18 * a));
        cairo_fill(cr);
    }

    double kx = x + w * frac;
    cairo_new_path(cr);
    cairo_set_line_width(cr, 2.2);
    set_color(cr, with_alpha(g_pal.color12, a));
    cairo_move_to(cr, x, cy);
    cairo_line_to(cr, kx, cy);
    cairo_stroke(cr);

    cairo_save(cr);
    cairo_translate(cr, kx, cy);
    cairo_rotate(cr, M_PI * 0.25);
    rounded_rect(cr, -4.1, -4.1, 8.2, 8.2, 1.2);
    set_color(cr, with_alpha(g_pal.fg, a));
    cairo_fill_preserve(cr);
    set_color(cr, with_alpha(g_pal.bg, a));
    cairo_set_line_width(cr, 1.3);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void cc_draw_rot_chev(cairo_t *cr, double cx, double cy, double sz, double prog, Color c) {
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, prog * M_PI);
    draw_ln_text_c(cr, "\uf078", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL, sz, 0.0, 0.0, c);
    cairo_restore(cr);
}

#define CC_MCACHE_SZ 64
typedef struct {
    uint32_t id;
    uint32_t hash;
    int len;
    int width_i;
    int max_col;
    int lines;
    double hc, hf;
    bool is_body;
    bool valid;
} CcWrapCache;
static CcWrapCache g_cc_mcache[CC_MCACHE_SZ];
static int g_cc_mcache_next = 0;

static void cc_mcache_invalidate(void) {
    memset(g_cc_mcache, 0, sizeof(g_cc_mcache));
    g_cc_mcache_next = 0;
}

static uint32_t cc_fnv_str(const char *s, int *out_len) {
    uint32_t h = 2166136261u;
    int n = 0;
    for (; s[n]; n++) {
        h ^= (unsigned char)s[n];
        h *= 16777619u;
    }
    if (out_len) *out_len = n;
    return h;
}

static void cc_get_wrap_metrics(cairo_t *cr, uint32_t id, bool is_body, const char *txt,
                                PangoWeight wt, double max_w, double sz, int max_col_lines,
                                int *out_lines, double *out_hc, double *out_hf) {
    *out_lines = 0;
    *out_hc = 0.0;
    *out_hf = 0.0;
    if (!txt || !txt[0] || max_w < 10.0) return;

    int len = 0;
    uint32_t hash = cc_fnv_str(txt, &len);
    int wi = (int)lround(max_w);
    for (int i = 0; i < CC_MCACHE_SZ; i++) {
        CcWrapCache *c = &g_cc_mcache[i];
        if (c->valid && c->id == id && c->is_body == is_body &&
            c->width_i == wi && c->max_col == max_col_lines &&
            c->len == len && c->hash == hash) {
            *out_lines = c->lines;
            *out_hc = c->hc;
            *out_hf = c->hf;
            return;
        }
    }

    PangoLayout *l = make_layout_styled(cr, txt, g_cfg.font_main, wt,
                                        PANGO_STYLE_NORMAL, sz, NULL, NULL);
    pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
    pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
    int lines = pango_layout_get_line_count(l);
    PangoRectangle logf;
    pango_layout_get_extents(l, NULL, &logf);
    double hf = (double)logf.height / PANGO_SCALE;
    double hc = hf;
    if (lines > max_col_lines) {
        pango_layout_set_height(l, -max_col_lines);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        PangoRectangle logc;
        pango_layout_get_extents(l, NULL, &logc);
        hc = (double)logc.height / PANGO_SCALE;
    }
    g_object_unref(l);

    CcWrapCache *dst = &g_cc_mcache[g_cc_mcache_next];
    g_cc_mcache_next = (g_cc_mcache_next + 1) % CC_MCACHE_SZ;
    *dst = (CcWrapCache){
        .id = id, .hash = hash, .len = len, .width_i = wi,
        .max_col = max_col_lines, .lines = lines, .hc = hc, .hf = hf,
        .is_body = is_body, .valid = true
    };
    *out_lines = lines;
    *out_hc = hc;
    *out_hf = hf;
}

static void cc_draw_wrapped_text(cairo_t *cr, const char *txt, PangoWeight wt,
                                 double x, double y, double max_w, double sz,
                                 int max_col_lines, bool collapsed, double clip_h, Color col) {
    if (!txt || !txt[0] || max_w < 10.0) return;
    PangoLayout *l = make_layout_styled(cr, txt, g_cfg.font_main, wt,
                                        PANGO_STYLE_NORMAL, sz, NULL, NULL);
    pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
    pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
    if (collapsed) {
        pango_layout_set_height(l, -max_col_lines);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    }
    cairo_save(cr);
    cairo_rectangle(cr, x - 1.0, y, max_w + 2.0, clip_h + 1.5);
    cairo_clip(cr);
    cairo_move_to(cr, x, y);
    set_color(cr, col);
    pango_cairo_show_layout(cr, l);
    cairo_restore(cr);
    g_object_unref(l);
}

static double cc_draw_notif_card(cairo_t *cr, double x, double y, double w,
                                 const NotifHistItem *it, const char *app_disp,
                                 int stack_extra, double a, bool interactive,
                                 double clip_top, double clip_bot) {
    bool crit = (it->urgency == 2);
    double tx = x + 11.0, tw = w - 22.0;
    bool has_body = (it->body[0] != 0);
    int sum_max = has_body ? 1 : 2;

    int s_lines = 0, b_lines = 0;
    double s_hc = 0.0, s_hf = 0.0, b_hc = 0.0, b_hf = 0.0;
    cc_get_wrap_metrics(cr, it->id, false, it->summary, PANGO_WEIGHT_BOLD, tw, 9.0, sum_max,
                        &s_lines, &s_hc, &s_hf);
    if (has_body)
        cc_get_wrap_metrics(cr, it->id, true, it->body, PANGO_WEIGHT_NORMAL, tw, 8.0, 2,
                            &b_lines, &b_hc, &b_hf);

    double bp = cc_body_prog(it->id);
    bool sum_over = (s_lines > sum_max);
    bool body_over = (b_lines > 2);
    bool can_exp = (sum_over || body_over || bp > 0.001);
    double cur_sh = sum_over ? (s_hc + (s_hf - s_hc) * bp) : s_hf;
    double cur_bh = body_over ? (b_hc + (b_hf - b_hc) * bp) : b_hf;
    double sum_y = y + 22.5;
    double body_y = sum_y + cur_sh + 3.0;
    double h = has_body ? (body_y - y + cur_bh + 9.0) : (sum_y - y + cur_sh + 10.0);

    if (y > clip_bot + 4.0 || y + h + 8.0 < clip_top - 4.0)
        return h;

    if (stack_extra >= 2) {
        rounded_rect(cr, x + 10.0, y + 7.0, w - 20.0, h, 4.0);
        set_color(cr, with_alpha(g_pal.bg, a));
        cairo_fill_preserve(cr);
        set_color(cr, with_alpha(g_pal.fg, 0.08 * a));
        cairo_set_line_width(cr, 0.75);
        cairo_stroke(cr);
    }
    if (stack_extra >= 1) {
        rounded_rect(cr, x + 5.0, y + 3.5, w - 10.0, h, 4.0);
        set_color(cr, with_alpha(g_pal.bg, a));
        cairo_fill_preserve(cr);
        set_color(cr, with_alpha(g_pal.fg, 0.11 * a));
        cairo_set_line_width(cr, 0.8);
        cairo_stroke(cr);
    }

    rounded_rect(cr, x, y, w, h, 4.0);
    set_color(cr, with_alpha(g_pal.bg, a));
    cairo_fill_preserve(cr);
    set_color(cr, with_alpha(crit ? g_pal.color12 : g_pal.fg, (crit ? 0.52 : 0.13) * a));
    cairo_set_line_width(cr, crit ? 1.0 : 0.85);
    cairo_stroke(cr);

    if (crit) {
        rounded_rect(cr, x, y + 10.0, 2.2, h - 20.0, 1.1);
        set_color(cr, with_alpha(g_pal.color12, a));
        cairo_fill(cr);
    }

    bool vis_hit = interactive && (y < clip_bot - 6.0) && (y + h > clip_top + 6.0);
    /* Register close & body-expand hitboxes before group expand so they win find_hit(). */
    if (vis_hit && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x + w - 22.0, y + 3.0, 18.0, 18.0, HIT_CC_NT_DEL, (int)it->id };
    if (vis_hit && can_exp && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x + w - 37.0, y + 3.0, 18.0, 18.0, HIT_CC_NT_BODY_TOGGLE, (int)it->id };
    if (vis_hit && stack_extra > 0 && g_nhits < MAX_HITS) {
        int gidx = -1;
        for (int g = 0; g < g_cc_ngroups; g++) {
            if (!strcasecmp(g_cc_groups[g].app, app_disp)) { gidx = g; break; }
        }
        if (gidx >= 0)
            g_hits[g_nhits++] = (HitBox){ x, y, w - (can_exp ? 40.0 : 24.0), h, HIT_CC_NT_GROUP, gidx };
    }

    char age[24], app_s[20];
    cc_fmt_age(it->ts, age, sizeof(age));
    truncate_utf8_cp(app_disp, app_s, sizeof(app_s), 14, 12);

    const char *ico = cc_app_icon(app_disp);
    double app_x = tx;
    if (ico) {
        draw_ln_text_l(cr, ico, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.4, tx, y + 13.5, with_alpha(crit ? g_pal.color12 : g_pal.fg, 0.90 * a));
        app_x = x + 25.0;
    }
    int app_w = 0;
    PangoLayout *la = make_layout_styled(cr, app_s, g_cfg.font_main, PANGO_WEIGHT_BOLD,
                                         PANGO_STYLE_NORMAL, 8.1, &app_w, NULL);
    draw_layout_left_vcenter(cr, la, app_x, y + 13.5, with_alpha(g_pal.fg, 0.78 * a));
    g_object_unref(la);
    if (crit)
        draw_ln_text_l(cr, "CRIT", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.6, app_x + app_w + 11.0, y + 13.5, with_alpha(g_pal.color12, a));

    double meta_r = can_exp ? (x + w - 40.0) : (x + w - 24.0);
    if (stack_extra > 0) {
        char st_lbl[32];
        snprintf(st_lbl, sizeof(st_lbl), "+%d more", stack_extra);
        draw_ln_text_r(cr, st_lbl, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.6, meta_r - (can_exp ? 4.0 : 0.0), y + 13.5, with_alpha(g_pal.color12, 0.95 * a));
    } else {
        draw_ln_text_r(cr, age, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.8, meta_r, y + 13.5, with_alpha(g_pal.fg, 0.64 * a));
    }
    if (can_exp)
        cc_draw_rot_chev(cr, x + w - 27.0, y + 13.5, 7.6, bp, with_alpha(g_pal.color12, 0.92 * a));
    draw_ln_text_c(cr, "\uf00d", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.8, x + w - 12.0, y + 13.5, with_alpha(g_pal.fg, 0.68 * a));

    if (s_lines > 0)
        cc_draw_wrapped_text(cr, it->summary, PANGO_WEIGHT_BOLD, tx, sum_y, tw, 9.0,
                             sum_max, sum_over && bp <= 0.02, cur_sh, with_alpha(g_pal.fg, a));
    if (b_lines > 0)
        cc_draw_wrapped_text(cr, it->body, PANGO_WEIGHT_NORMAL, tx, body_y, tw, 8.0,
                             2, body_over && bp <= 0.02, cur_bh, with_alpha(g_pal.fg, 0.78 * a));
    return h;
}

static double cc_draw_subrow(cairo_t *cr, double x, double y, double w,
                             const NotifHistItem *it, double a, bool interactive,
                             double clip_top, double clip_bot) {
    double tx = x + 10.0, tw = w - 20.0;
    double sum_w = w - 74.0;
    bool has_body = (it->body[0] != 0);
    int sum_max = has_body ? 1 : 2;

    int s_lines = 0, b_lines = 0;
    double s_hc = 0.0, s_hf = 0.0, b_hc = 0.0, b_hf = 0.0;
    cc_get_wrap_metrics(cr, it->id, false, it->summary, PANGO_WEIGHT_BOLD, sum_w, 8.5, sum_max,
                        &s_lines, &s_hc, &s_hf);
    if (has_body)
        cc_get_wrap_metrics(cr, it->id, true, it->body, PANGO_WEIGHT_NORMAL, tw, 7.8, 2,
                            &b_lines, &b_hc, &b_hf);

    double bp = cc_body_prog(it->id);
    bool sum_over = (s_lines > sum_max);
    bool body_over = (b_lines > 2);
    bool can_exp = (sum_over || body_over || bp > 0.001);
    double cur_sh = sum_over ? (s_hc + (s_hf - s_hc) * bp) : s_hf;
    double cur_bh = body_over ? (b_hc + (b_hf - b_hc) * bp) : b_hf;
    double sum_y = y + 7.5;
    double body_y = sum_y + cur_sh + 3.0;
    double h = has_body ? (body_y - y + cur_bh + 8.0) : (sum_y - y + cur_sh + 8.5);

    if (y > clip_bot + 4.0 || y + h < clip_top - 4.0)
        return h;

    bool vis_hit = interactive && (y < clip_bot - 6.0) && (y + h > clip_top + 6.0);
    if (vis_hit && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x + w - 22.0, y + 2.0, 19.0, 19.0, HIT_CC_NT_DEL, (int)it->id };
    if (vis_hit && can_exp && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x + w - 37.0, y + 2.0, 18.0, 18.0, HIT_CC_NT_BODY_TOGGLE, (int)it->id };

    rounded_rect(cr, x, y, w, h, 4.0);
    set_color(cr, with_alpha(g_pal.bg, a));
    cairo_fill_preserve(cr);
    set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
    cairo_set_line_width(cr, 0.75);
    cairo_stroke(cr);

    char age[24];
    cc_fmt_age(it->ts, age, sizeof(age));

    if (s_lines > 0)
        cc_draw_wrapped_text(cr, it->summary, PANGO_WEIGHT_BOLD, tx, sum_y, sum_w, 8.5,
                             sum_max, sum_over && bp <= 0.02, cur_sh, with_alpha(g_pal.fg, 0.96 * a));
    draw_ln_text_r(cr, age, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   7.5, can_exp ? (x + w - 40.0) : (x + w - 23.0), y + 12.5, with_alpha(g_pal.fg, 0.62 * a));
    if (can_exp)
        cc_draw_rot_chev(cr, x + w - 26.0, y + 12.5, 7.2, bp, with_alpha(g_pal.color12, 0.92 * a));
    draw_ln_text_c(cr, "\uf00d", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.5, x + w - 11.0, y + 12.5, with_alpha(g_pal.fg, 0.64 * a));
    if (b_lines > 0)
        cc_draw_wrapped_text(cr, it->body, PANGO_WEIGHT_NORMAL, tx, body_y, tw, 7.8,
                             2, body_over && bp <= 0.02, cur_bh, with_alpha(g_pal.fg, 0.74 * a));
    return h;
}

static void draw_control_body(cairo_t *cr, double x, double y, double w, double h, double a) {
    if (a <= 0.01) return;
    cc_tick_notif_anims(anim_now_sec());
    g_cc_panel_x = x;
    g_cc_panel_w = w;

    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, x + 14.0, y, w - 28.0, 1.0);
    cairo_fill(cr);

    double lx = x + 15.0, lw = 296.0;
    g_cc_slider_x = lx;
    g_cc_slider_w = lw;

    draw_ln_text_l(cr, "Controls", g_cfg.font_serif, PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC,
                   14.2, lx, y + 19.0, with_alpha(g_pal.fg, a));
    char stat[40];
    if (g_temp.present && g_bat.present) snprintf(stat, sizeof(stat), "%d\u00b0C  \u00b7  %d%%", g_temp.temp_c, g_bat.cap);
    else if (g_bat.present) snprintf(stat, sizeof(stat), "%d%%", g_bat.cap);
    else if (g_temp.present) snprintf(stat, sizeof(stat), "%d\u00b0C", g_temp.temp_c);
    else stat[0] = 0;
    if (stat[0])
        draw_ln_text_r(cr, stat, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                       8.2, lx + lw - 38.0, y + 19.0, with_alpha(g_pal.fg, 0.72 * a));

    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ lx + lw - 26.0, y + 11.0, 26.0, 16.5, HIT_CC_MODE3D, 0 };
    rounded_rect(cr, lx + lw - 26.0, y + 11.0, 26.0, 16.5, 2.0);
    set_color(cr, with_alpha(g_cc_3d_mode ? g_pal.color12 : g_pal.fg, (g_cc_3d_mode ? 1.0 : 0.16) * a));
    cairo_fill(cr);
    draw_ln_text_c(cr, g_cc_3d_mode ? "3D" : "2D", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   8.0, lx + lw - 13.0, y + 19.2, with_alpha(g_cc_3d_mode ? g_pal.color0 : g_pal.fg, a));

    /* 2x2 quick tiles: Wi-Fi, Bluetooth, DND | Boost, Limit Charge */
    double tw = (lw - 8.0) * 0.5, th = 44.0;
    bool wifi_on = (g_net.type == 1 || g_net.type == 2);
    cc_draw_tile(cr, lx, y + 38.0, tw, th, "\U000f0928", "Wi-Fi",
                 g_cc_wifi_ssid[0] ? g_cc_wifi_ssid : (wifi_on ? "Connected" : "Offline"),
                 wifi_on, a, HIT_CC_WIFI, 0);
    cc_draw_tile(cr, lx + tw + 8.0, y + 38.0, tw, th, "\uf293", "Bluetooth",
                 !g_cc_bt_present ? "N/A" : (g_cc_bt_on ? "On" : "Off"),
                 g_cc_bt_present && g_cc_bt_on, a, HIT_CC_BT, 0);
    cc_draw_dnd_boost_slot(cr, lx, y + 90.0, tw, th, a);
    char chg_sub[32];
    if (!g_cc_chg_present) {
        snprintf(chg_sub, sizeof(chg_sub), "N/A");
    } else if (g_cc_chg_limit == 80) {
        snprintf(chg_sub, sizeof(chg_sub), "80%% cap");
    } else if (g_cc_chg_soak_rem >= 0) {
        long mins = (long)((g_cc_chg_soak_rem + 59) / 60);
        snprintf(chg_sub, sizeof(chg_sub), "100%% \xc2\xb7 %ldh%02ldm", mins / 60, mins % 60);
    } else {
        snprintf(chg_sub, sizeof(chg_sub), "100%% full");
    }
    cc_draw_tile(cr, lx + tw + 8.0, y + 90.0, tw, th,
                 (g_cc_chg_limit == 80) ? "\uf241" : "\uf240", "Limit Charge",
                 chg_sub, g_cc_chg_present && g_cc_chg_limit == 80, a, HIT_CC_CHARGE, 0);

    /* Power profile selector (outline-only container) */
    double py = y + 144.0, ph = 30.0;
    rounded_rect(cr, lx, py, lw, ph, 4.0);
    set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
    cairo_set_line_width(cr, 0.85);
    cairo_stroke(cr);
    const char *picos[] = {"\uf06c", "\uf24e", "\uf0e7"};
    const char *plbls[] = {"Quiet", "Balanced", "Perf"};
    int pidx = cc_active_profile_idx();
    double sw = (lw - 6.0) / 3.0;
    for (int i = 0; i < 3; i++) {
        double sx = lx + 3.0 + i * sw;
        bool act = (i == pidx);
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ sx, py + 2.0, sw, ph - 4.0, HIT_CC_PROFILE, i };
        if (act) {
            rounded_rect(cr, sx, py + 3.0, sw, ph - 6.0, 2.0);
            set_color(cr, with_alpha(g_pal.color12, a));
            cairo_fill(cr);
        }
        Color tc = act ? with_alpha(g_pal.color0, a) : with_alpha(g_pal.fg, 0.78 * a);
        int lw_t = 0;
        PangoLayout *l = make_layout_styled(cr, plbls[i], g_cfg.font_main,
                                            act ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_MEDIUM,
                                            PANGO_STYLE_NORMAL, 8.4, &lw_t, NULL);
        double tx = sx + (sw - (13.0 + lw_t)) * 0.5;
        draw_ln_text_l(cr, picos[i], g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.4, tx, py + ph * 0.5, tc);
        draw_layout_left_vcenter(cr, l, tx + 13.0, py + ph * 0.5, tc);
        g_object_unref(l);
    }

    /* Single outline card wrapping all 3 sliders (exact fioren-bar 6.0 corner radius & balanced gaps) */
    double sl_y = y + 184.0, sl_h = 142.0;
    double sl_px = 14.0;
    double sl_ix = lx + sl_px, sl_iw = lw - sl_px * 2.0;
    g_cc_slider_x = sl_ix;
    g_cc_slider_w = sl_iw;

    rounded_rect(cr, lx, sl_y, lw, sl_h, 4.0);
    set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
    cairo_set_line_width(cr, 0.85);
    cairo_stroke(cr);

    char vbuf[16], mbuf[16], bbuf[16];
    int vv = (g_sound.vol >= 0 && !g_sound.muted) ? g_sound.vol : 0;
    int mv = (g_sound.mic_vol >= 0 && !g_sound.mic_muted) ? g_sound.mic_vol : 0;
    int bv = g_bl.present ? g_bl.pct : 0;
    if (g_sound.muted) snprintf(vbuf, sizeof(vbuf), "Mute"); else snprintf(vbuf, sizeof(vbuf), "%d%%", vv);
    if (!g_sound.mic_present) snprintf(mbuf, sizeof(mbuf), "N/A");
    else if (g_sound.mic_muted) snprintf(mbuf, sizeof(mbuf), "Mute");
    else snprintf(mbuf, sizeof(mbuf), "%d%%", mv);
    if (g_bl.present) snprintf(bbuf, sizeof(bbuf), "%d%%", bv); else snprintf(bbuf, sizeof(bbuf), "N/A");

    cc_draw_slider(cr, sl_ix, sl_y + 15.0, sl_iw, g_sound.muted ? "\U000f0581" : "\uf028",
                   "Volume", vv / 100.0, vbuf, a, 0);
    cc_draw_slider(cr, sl_ix, sl_y + 58.0, sl_iw, g_sound.mic_muted ? "\uf131" : "\uf130",
                   "Microphone", mv / 100.0, mbuf, a, 1);
    cc_draw_slider(cr, sl_ix, sl_y + 101.0, sl_iw, "\U000f00de",
                   "Brightness", bv / 100.0, bbuf, a, 2);

    /* Vertical hairline divider */
    double dx = lx + lw + 15.0;
    set_color(cr, with_alpha(g_pal.fg, 0.12 * a));
    cairo_rectangle(cr, dx, y + 14.0, 1.0, h - 28.0);
    cairo_fill(cr);

    /* Right column: Grouped notification history + taller Media card below */
    double nx = dx + 15.0, nw = w - (nx - x) - 15.0;
    cc_build_groups();

    int nt_w = 0;
    PangoLayout *ln = make_layout_styled(cr, "Notifications", g_cfg.font_serif,
                                         PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 14.2, &nt_w, NULL);
    draw_layout_left_vcenter(cr, ln, nx, y + 19.0, with_alpha(g_pal.fg, a));
    g_object_unref(ln);
    char cnt_lbl[32];
    if (g_nt_dnd) snprintf(cnt_lbl, sizeof(cnt_lbl), "\u00b7 %d silenced", g_nt_nhist);
    else snprintf(cnt_lbl, sizeof(cnt_lbl), "\u00b7 %d", g_nt_nhist);
    draw_ln_text_l(cr, cnt_lbl, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.2, nx + nt_w + 8.0, y + 19.5, with_alpha(g_nt_dnd ? g_pal.color12 : g_pal.fg, (g_nt_dnd ? 0.92 : 0.68) * a));

    /* Flat Clear All (icon + text only, zero red bg) */
    int cw_clr = 0;
    PangoLayout *lclr = make_layout_styled(cr, "Clear All", g_cfg.font_main, PANGO_WEIGHT_MEDIUM,
                                           PANGO_STYLE_NORMAL, 8.3, &cw_clr, NULL);
    double clr_x = nx + nw - cw_clr;
    draw_layout_left_vcenter(cr, lclr, clr_x, y + 19.0, with_alpha(g_pal.fg, 0.80 * a));
    g_object_unref(lclr);
    draw_ln_text_r(cr, "\uf1f8", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.4, clr_x - 5.0, y + 19.0, with_alpha(g_pal.fg, 0.80 * a));
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ clr_x - 20.0, y + 8.0, (double)cw_clr + 24.0, 22.0, HIT_CC_NT_CLEAR, 0 };

    double mh = 62.0;
    double my = y + 326.0 - mh;
    double clip_top = y + 32.0, clip_bot = my - 8.0;
    double active_max_scroll = 0.0;

    if (g_nt_nhist == 0) {
        g_cc_scroll_max = 0.0;
        g_cc_scroll_target = 0.0;
        g_cc_scroll_y = 0.0;
        draw_ln_text_c(cr, g_nt_dnd ? "Do Not Disturb active" : "No notifications",
                       g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                       9.4, nx + nw * 0.5, (clip_top + clip_bot) * 0.5, with_alpha(g_pal.fg, 0.58 * a));
    } else {
        cairo_save(cr);
        cairo_rectangle(cr, nx - 2.0, clip_top, nw + 4.0, clip_bot - clip_top);
        cairo_clip(cr);

        double gp = g_cc_grp_prog;
        bool target_exp = (g_cc_expanded_app[0] != 0);

        double snap_sc = g_render_sc > 0.25 ? g_render_sc : 1.0;

        double ov_fade = 1.0 - gp * 1.85;
        if (ov_fade < 0.0) ov_fade = 0.0;
        if (ov_fade > 1.0) ov_fade = 1.0;
        if (ov_fade > 0.005) {
            double oa = a * ov_fade;
            double oy_off = floor((-8.0 * gp) * snap_sc + 0.5) / snap_sc;
            double scr = target_exp ? 0.0 : floor(g_cc_scroll_y * snap_sc + 0.5) / snap_sc;
            double gy0 = y + 36.0 + oy_off - scr;
            double gy = gy0;
            double last_gap = 0.0;
            double last_tail = 0.0;
            for (int g = 0; g < g_cc_ngroups; g++) {
                CcNotifGroup *ng = &g_cc_groups[g];
                int extra = ng->count - 1;
                double ch = cc_draw_notif_card(cr, nx, gy, nw, &g_nt_hist[ng->first_idx],
                                               ng->app, extra, oa, !target_exp, clip_top, clip_bot);
                last_tail = (extra >= 2 ? 8.0 : (extra == 1 ? 4.5 : 0.0));
                last_gap = (extra >= 2 ? 14.0 : (extra == 1 ? 10.5 : 7.0));
                gy += ch + last_gap;
            }
            if (!target_exp && g_cc_ngroups > 0) {
                double total_h = (gy - last_gap + last_tail) - gy0;
                double vis_h = clip_bot - (y + 36.0);
                active_max_scroll = total_h > vis_h ? (total_h - vis_h) : 0.0;
            }
        }

        double ex_fade = (gp - 0.30) / 0.70;
        if (ex_fade < 0.0) ex_fade = 0.0;
        if (ex_fade > 1.0) ex_fade = 1.0;
        if (ex_fade > 0.005 && g_cc_grp_shown[0]) {
            double ea = a * ex_fade;
            double ey_off = floor(((1.0 - gp) * 10.0) * snap_sc + 0.5) / snap_sc;
            const char *app_key = g_cc_grp_shown;
            int gcnt = 0;
            for (int i = 0; i < g_nt_nhist; i++) {
                const char *ap = g_nt_hist[i].app[0] ? g_nt_hist[i].app : g_cfg.notify_app_fallback;
                if (!strcasecmp(ap, app_key)) gcnt++;
            }
            char ghdr[64];
            snprintf(ghdr, sizeof(ghdr), "%s  \u00b7  %d grouped", app_key, gcnt);
            double hy = y + 43.0 + ey_off;
            const char *gico = cc_app_icon(app_key);
            double ghdr_x = nx + 2.0;
            if (gico) {
                draw_ln_text_l(cr, gico, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                               8.6, nx + 2.0, hy, with_alpha(g_pal.color12, ea));
                ghdr_x = nx + 17.0;
            }
            draw_ln_text_l(cr, ghdr, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                           8.3, ghdr_x, hy, with_alpha(g_pal.fg, ea));
            draw_ln_text_r(cr, "\uf077", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                           7.6, nx + nw - 76.0, hy, with_alpha(g_pal.color12, 0.92 * ea));
            draw_ln_text_r(cr, "Collapse", g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                           7.8, nx + nw - 32.0, hy, with_alpha(g_pal.fg, 0.78 * ea));
            draw_ln_text_r(cr, "Clear", g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                           7.8, nx + nw, hy, with_alpha(g_pal.fg, 0.70 * ea));
            if (target_exp) {
                if (g_nhits < MAX_HITS)
                    g_hits[g_nhits++] = (HitBox){ nx + nw - 88.0, y + 33.0, 58.0, 20.0, HIT_CC_NT_COLLAPSE, 0 };
                if (g_nhits < MAX_HITS)
                    g_hits[g_nhits++] = (HitBox){ nx + nw - 28.0, y + 33.0, 30.0, 20.0, HIT_CC_NT_CLEAR_APP, 0 };
            }

            double sub_top = y + 54.0 + ey_off;
            cairo_save(cr);
            cairo_rectangle(cr, nx - 2.0, sub_top, nw + 4.0, clip_bot - sub_top);
            cairo_clip(cr);

            double scr = target_exp ? floor(g_cc_scroll_y * snap_sc + 0.5) / snap_sc : 0.0;
            double sy0 = y + 57.0 + ey_off - scr;
            double sy = sy0;
            int shown = 0;
            for (int i = 0; i < g_nt_nhist; i++) {
                const char *ap = g_nt_hist[i].app[0] ? g_nt_hist[i].app : g_cfg.notify_app_fallback;
                if (strcasecmp(ap, app_key) != 0) continue;
                double row_h = cc_draw_subrow(cr, nx + 13.0, sy, nw - 13.0, &g_nt_hist[i],
                                              ea, target_exp, sub_top, clip_bot);
                sy += row_h + 6.0;
                shown++;
            }
            if (shown > 0) {
                double total_h = (sy - 6.0) - sy0;
                double rail_h = total_h * gp;
                if (rail_h > 1.0) {
                    set_color(cr, with_alpha(g_pal.color12, 0.42 * ea));
                    cairo_rectangle(cr, nx + 4.5, sy0, 1.5, rail_h);
                    cairo_fill(cr);
                }
                if (target_exp) {
                    double vis_h = clip_bot - (y + 57.0);
                    active_max_scroll = total_h > vis_h ? (total_h - vis_h) : 0.0;
                }
            }
            cairo_restore(cr);
        }

        /* Keep scroll bounds clamped cleanly without showing a scrollbar thumb */
        g_cc_scroll_max = active_max_scroll;
        if (g_cc_scroll_target > g_cc_scroll_max) {
            g_cc_scroll_target = g_cc_scroll_max;
            g_dirty = true;
        }
        if (g_cc_scroll_y > g_cc_scroll_max + 0.25) {
            g_cc_scroll_target = g_cc_scroll_max;
            g_dirty = true;
        }

        cairo_restore(cr);
    }

    /* Taller Media card at bottom of Notifications column (aligned with left Sliders card) */
    rounded_rect(cr, nx, my, nw, mh, 4.0);
    set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
    cairo_set_line_width(cr, 0.85);
    cairo_stroke(cr);

    double art_sz = 44.0;
    media_draw_art(cr, nx + 9.0, my + 9.0, art_sz, 2.0, a);

    double cx_next = nx + nw - 23.0;
    double cx_play = cx_next - 33.0;
    double cx_prev = cx_play - 33.0;
    double tx = nx + 9.0 + art_sz + 10.0;
    double max_tw = (cx_prev - 18.0) - tx;
    if (max_tw > 20.0) {
        const char *m_art = (g_media.active && g_media.artist[0]) ? g_media.artist : "No Media";
        char m_ttl[160];
        if (g_media.active && g_media.title[0])
            snprintf(m_ttl, sizeof(m_ttl), "%s \u00b7 %s", g_media.title, g_media.playing ? "Playing" : "Paused");
        else
            snprintf(m_ttl, sizeof(m_ttl), "Idle");

        PangoLayout *la_m = make_layout_styled(cr, m_art, g_cfg.font_serif,
                                               PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 11.8, NULL, NULL);
        pango_layout_set_single_paragraph_mode(la_m, TRUE);
        pango_layout_set_width(la_m, (int)(max_tw * PANGO_SCALE));
        pango_layout_set_ellipsize(la_m, PANGO_ELLIPSIZE_END);
        draw_layout_left_vcenter(cr, la_m, tx, my + 22.0, with_alpha(g_pal.fg, (g_media.active ? 1.0 : 0.70) * a));
        g_object_unref(la_m);

        PangoLayout *lt_m = make_layout_styled(cr, m_ttl, g_cfg.font_main,
                                               PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 8.2, NULL, NULL);
        pango_layout_set_single_paragraph_mode(lt_m, TRUE);
        pango_layout_set_width(lt_m, (int)(max_tw * PANGO_SCALE));
        pango_layout_set_ellipsize(lt_m, PANGO_ELLIPSIZE_END);
        draw_layout_left_vcenter(cr, lt_m, tx, my + 40.0, with_alpha(g_pal.fg, 0.70 * a));
        g_object_unref(lt_m);
    }

    if (g_nhits < MAX_HITS) g_hits[g_nhits++] = (HitBox){ cx_prev - 15.0, my + 9.0, 30.0, 44.0, HIT_CC_MEDIA_PREV, 0 };
    if (g_nhits < MAX_HITS) g_hits[g_nhits++] = (HitBox){ cx_play - 16.0, my + 9.0, 32.0, 44.0, HIT_CC_MEDIA_TOGGLE, 0 };
    if (g_nhits < MAX_HITS) g_hits[g_nhits++] = (HitBox){ cx_next - 15.0, my + 9.0, 30.0, 44.0, HIT_CC_MEDIA_NEXT, 0 };

    draw_ln_text_c(cr, "\uf048", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   10.5, cx_prev, my + mh * 0.5, with_alpha(g_pal.fg, 0.84 * a));
    cairo_new_path(cr);
    cairo_arc(cr, cx_play, my + mh * 0.5, 12.5, 0, 2.0 * M_PI);
    set_color(cr, with_alpha(g_pal.color12, a));
    cairo_fill(cr);
    draw_ln_text_c(cr, g_media.playing ? "\uf04c" : "\uf04b", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   9.2, g_media.playing ? cx_play : cx_play + 0.8, my + mh * 0.5, with_alpha(g_pal.color0, a));
    draw_ln_text_c(cr, "\uf051", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   10.5, cx_next, my + mh * 0.5, with_alpha(g_pal.fg, 0.84 * a));
}

#endif
