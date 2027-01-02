#ifndef FIOREN_WIFI_H
#define FIOREN_WIFI_H

#include <fcntl.h>
#include <sys/wait.h>

#define WF_PANEL_W  648.0
#define WF_PANEL_H  342.0
#define WF_PAD      12.0
#define WF_R_CARD   4.0
#define WF_R_INNER  2.0
#define WF_R_BADGE  2.0
#define WF_LINE_W   0.85

#define WF_MAX_NETS  64
#define WF_MAX_SAVED 48
#define WF_BIN       "/usr/local/sbin/fioren-wifictl"

typedef enum {
    WF_VIEW_LIST = 0,
    WF_VIEW_PSK,
    WF_VIEW_ENTERPRISE,
    WF_VIEW_HIDDEN,
    WF_VIEW_SAVED,
    WF_VIEW_DETAILS,
} WfView;

typedef enum {
    WF_PORTAL_UNKNOWN = 0,
    WF_PORTAL_ONLINE,
    WF_PORTAL_REQUIRED,
    WF_PORTAL_NO_INET,
} WfPortalState;

typedef struct {
    char ssid[65];
    char bssid[24];
    int rssi;
    int freq;
    int channel;
    char bands[20];
    char sec[16];
    int saved_id;
    bool connected;
    bool autoconnect;
} WfNet;

typedef struct {
    int id;
    char ssid[65];
    char sec[16];
    bool disabled;
    bool autoconnect;
    char mac_mode[12];
    char ip_mode[12];
    char ip4[32];
    char gw[32];
    char dns[96];
    char band_pref[12];
    bool hidden;
    char eap[16];
    char phase2[16];
    char identity[128];
    char anon_id[128];
    char domain_match[128];
    char ca_mode[16];
    char ca_path[256];
} WfSaved;

typedef struct {
    int fd;
    pid_t pid;
    int kind; /* 1=status, 2=list, 3=connect, 4=probe, 5=simple */
    double start_ts;
    char buf[65536];
    size_t len;
} WfJob;

static struct {
    bool hw_loaded;
    char iface[32];
    char hw_label[192];
    char rfkill[16];
    bool wpa_ok;
    bool doas_err;
    char eth_iface[32];
    bool eth_up;
    char eth_ip[32];

    char state[32];
    char ssid[65];
    char bssid[24];
    int freq, channel, rssi, link_mbps;
    char band[16], width[20], wifi_gen[20], security[16];
    char ip4[32], gw[32], dns[128], mac[32], mac_mode[12];
    int net_id;

    WfPortalState portal;
    char portal_url[256];
    char opt114_url[256];
    bool portal_notified;
    double recheck_at[3];
    int recheck_idx;

    char last_err[24];
    char last_err_detail[160];
    char status_msg[96];
    char target_ssid[65];
    bool connecting;
    bool scanning;

    /* Smooth 60 FPS UI animation state. */
    double anim_ts;
    double view_anim_t0;
    int view_anim_dir;
    double radio_p;
    double auto_p;
    double hidden_p;
    double portal_p;
    double adv_p;
    double spin_angle;
    double scroll_y;
    double row_hl[WF_MAX_NETS];
    double row_conn[WF_MAX_NETS];
    double saved_hl[WF_MAX_SAVED];
    double saved_conn[WF_MAX_SAVED];
    double qa_hl[2];
    int hover_row;
    int hover_saved;
    int hover_qa;
    bool anim_inited;

    WfNet nets[WF_MAX_NETS];
    int nnets;
    WfSaved saved[WF_MAX_SAVED];
    int nsaved;

    WfView view;
    WfView prev_view;
    int sel;
    int scroll;
    int saved_sel;
    int saved_scroll;
    int focus_field;
    bool show_pw;
    bool adv_open;
    bool capslock;

    /* Active form fields. */
    char f_ssid[65];
    char f_sec[16];
    char f_psk[128];
    char f_ident[128];
    char f_pass[128];
    char f_anon[128];
    char f_domain[128];
    char f_eap[16];
    char f_phase2[16];
    char f_ca_mode[16];
    char f_ca_path[256];
    char f_band[12];
    char f_mac[12];
    char f_ip_mode[12];
    char f_ip4[32];
    char f_gw[32];
    char f_dns[96];
    bool f_hidden;
    bool f_autoconnect;
    int f_saved_id;
    int f_rssi;

    /* Error card inline retry buffer. */
    char err_pw[128];
    bool err_show_pw;
    bool err_focus;
    char err_ssid[65];

    WfJob job[2]; /* 0=query (status/list), 1=action (connect/probe/simple) */
    pid_t reap_pids[64];
    int n_reap_pids;
    double last_poll_ts;
    double next_probe_ts;
    int probe_fail_count;
    char last_probe_ssid[65];
    bool need_list_after_status;
    bool need_refresh_after_action;
} g_wf = {
    .recheck_idx = 3,
    .job = { { .fd = -1, .pid = -1 }, { .fd = -1, .pid = -1 } },
    .hover_row = -1,
    .hover_saved = -1,
    .hover_qa = -1,
};

static double wf_ease_out(double t) {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    double u = 1.0 - t;
    return 1.0 - u * u * u;
}

static Color wf_mix(Color a, Color b, double t) {
    if (t <= 0.0) return a;
    if (t >= 1.0) return b;
    return (Color){
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t,
    };
}

static bool wf_step_val(double *cur, double target, double rate, double dt) {
    double diff = target - *cur;
    if (fabs(diff) <= 0.003) {
        *cur = target;
        return false;
    }
    double k = 1.0 - exp(-rate * dt);
    *cur += diff * k;
    return true;
}

static void wf_wipe_secrets(void) {
    explicit_bzero(g_wf.f_psk, sizeof(g_wf.f_psk));
    explicit_bzero(g_wf.f_pass, sizeof(g_wf.f_pass));
    explicit_bzero(g_wf.err_pw, sizeof(g_wf.err_pw));
}

static void wf_set_view(WfView v, int dir) {
    if (g_wf.view == v) return;
    if (v == WF_VIEW_LIST) wf_wipe_secrets();
    g_wf.view = v;
    g_wf.view_anim_t0 = anim_now_sec();
    g_wf.view_anim_dir = dir;
    g_wf.hover_row = -1;
    g_wf.hover_saved = -1;
    g_wf.hover_qa = -1;
    g_dirty = true;
}

static void wf_on_hover(HitBox *h) {
    if (!g_ln_open || g_ln_mode != 6) {
        if (g_wf.f_psk[0] || g_wf.f_pass[0] || g_wf.err_pw[0])
            wf_wipe_secrets();
        return;
    }

    if (g_wf.scanning && g_wf.job[0].fd < 0 && g_wf.job[1].fd < 0) {
        g_wf.scanning = false;
        g_dirty = true;
    }
    int nr = -1, ns = -1, nq = -1;
    if (h) {
        if (h->kind == HIT_WF_ROW) nr = h->arg;
        else if (h->kind == HIT_WF_SAVED_ROW) ns = h->arg;
        else if (h->kind == HIT_WF_ACT && (h->arg == 3 || h->arg == 4)) nq = h->arg - 3;
    }
    if (nr != g_wf.hover_row || ns != g_wf.hover_saved || nq != g_wf.hover_qa) {
        g_wf.hover_row = nr;
        g_wf.hover_saved = ns;
        g_wf.hover_qa = nq;
        g_dirty = true;
    }
}

static bool wf_needs_frame(void) {
    if (!g_ln_open || g_ln_mode != 6) return false;
    double now = anim_now_sec();
    if (now - g_wf.view_anim_t0 < 0.24) return true;
    if (g_wf.scanning || g_wf.connecting) return true;
    bool radio_on = (strcmp(g_wf.rfkill, "soft") != 0 && strcmp(g_wf.rfkill, "hard") != 0);
    if (fabs(g_wf.radio_p - (radio_on ? 1.0 : 0.0)) > 0.004) return true;
    if (fabs(g_wf.auto_p - (g_wf.f_autoconnect ? 1.0 : 0.0)) > 0.004) return true;
    if (fabs(g_wf.hidden_p - (g_wf.f_hidden ? 1.0 : 0.0)) > 0.004) return true;
    double pt = (g_wf.portal == WF_PORTAL_REQUIRED && g_wf.view == WF_VIEW_LIST) ? 1.0 : 0.0;
    if (fabs(g_wf.portal_p - pt) > 0.004) return true;
    if (fabs(g_wf.adv_p - (g_wf.adv_open ? 1.0 : 0.0)) > 0.004) return true;
    if (fabs(g_wf.scroll_y - (double)g_wf.scroll) > 0.004) return true;
    for (int i = 0; i < g_wf.nnets; i++) {
        bool hl = (i == g_wf.sel || i == g_wf.hover_row);
        if (fabs(g_wf.row_hl[i] - (hl ? 1.0 : 0.0)) > 0.004) return true;
        if (fabs(g_wf.row_conn[i] - (g_wf.nets[i].connected ? 1.0 : 0.0)) > 0.004) return true;
    }
    bool conn = (!strcmp(g_wf.state, "COMPLETED") && g_wf.ssid[0]);
    for (int i = 0; i < g_wf.nsaved; i++) {
        bool hl = (i == g_wf.saved_sel || i == g_wf.hover_saved);
        bool sc = (conn && !strcmp(g_wf.saved[i].ssid, g_wf.ssid));
        if (fabs(g_wf.saved_hl[i] - (hl ? 1.0 : 0.0)) > 0.004) return true;
        if (fabs(g_wf.saved_conn[i] - (sc ? 1.0 : 0.0)) > 0.004) return true;
    }
    for (int i = 0; i < 2; i++) {
        if (fabs(g_wf.qa_hl[i] - (i == g_wf.hover_qa ? 1.0 : 0.0)) > 0.004) return true;
    }
    return false;
}

static void wf_tick_anims(void) {
    double now = anim_now_sec();
    bool radio_on = (strcmp(g_wf.rfkill, "soft") != 0 && strcmp(g_wf.rfkill, "hard") != 0);
    double pt = (g_wf.portal == WF_PORTAL_REQUIRED && g_wf.view == WF_VIEW_LIST) ? 1.0 : 0.0;
    if (!g_wf.anim_inited) {
        g_wf.anim_inited = true;
        g_wf.anim_ts = now;
        g_wf.radio_p = radio_on ? 1.0 : 0.0;
        g_wf.auto_p = g_wf.f_autoconnect ? 1.0 : 0.0;
        g_wf.hidden_p = g_wf.f_hidden ? 1.0 : 0.0;
        g_wf.portal_p = pt;
        g_wf.adv_p = g_wf.adv_open ? 1.0 : 0.0;
        g_wf.scroll_y = (double)g_wf.scroll;
        return;
    }
    double dt = now - g_wf.anim_ts;
    g_wf.anim_ts = now;
    if (dt < 0.0) dt = 0.0;
    if (dt > 0.05) dt = 0.05;

    wf_step_val(&g_wf.radio_p, radio_on ? 1.0 : 0.0, 16.0, dt);
    wf_step_val(&g_wf.auto_p, g_wf.f_autoconnect ? 1.0 : 0.0, 16.0, dt);
    wf_step_val(&g_wf.hidden_p, g_wf.f_hidden ? 1.0 : 0.0, 16.0, dt);
    wf_step_val(&g_wf.portal_p, pt, 13.0, dt);
    wf_step_val(&g_wf.adv_p, g_wf.adv_open ? 1.0 : 0.0, 15.0, dt);
    wf_step_val(&g_wf.scroll_y, (double)g_wf.scroll, 14.0, dt);
    if (g_wf.scanning || g_wf.connecting) {
        g_wf.spin_angle += dt * 6.5;
        if (g_wf.spin_angle > M_PI * 2.0) g_wf.spin_angle -= M_PI * 2.0;
    }
    for (int i = 0; i < g_wf.nnets; i++) {
        bool hl = (i == g_wf.sel || i == g_wf.hover_row);
        wf_step_val(&g_wf.row_hl[i], hl ? 1.0 : 0.0, 18.0, dt);
        wf_step_val(&g_wf.row_conn[i], g_wf.nets[i].connected ? 1.0 : 0.0, 12.0, dt);
    }
    bool conn = (!strcmp(g_wf.state, "COMPLETED") && g_wf.ssid[0]);
    for (int i = 0; i < g_wf.nsaved; i++) {
        bool hl = (i == g_wf.saved_sel || i == g_wf.hover_saved);
        bool sc = (conn && !strcmp(g_wf.saved[i].ssid, g_wf.ssid));
        wf_step_val(&g_wf.saved_hl[i], hl ? 1.0 : 0.0, 18.0, dt);
        wf_step_val(&g_wf.saved_conn[i], sc ? 1.0 : 0.0, 12.0, dt);
    }
    for (int i = 0; i < 2; i++)
        wf_step_val(&g_wf.qa_hl[i], i == g_wf.hover_qa ? 1.0 : 0.0, 18.0, dt);
}

static bool wf_read_trim(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = (fgets(out, (int)cap, f) != NULL);
    fclose(f);
    if (!ok) return false;
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ' || out[n - 1] == '\t'))
        out[--n] = 0;
    return n > 0;
}

static void wf_strip_0x(char *s) {
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        memmove(s, s + 2, strlen(s + 2) + 1);
    for (char *p = s; *p; p++) *p = (char)tolower((unsigned char)*p);
}

static void wf_detect_hw_local(void) {
    if (g_wf.hw_loaded && g_wf.hw_label[0]) return;
    g_wf.hw_loaded = true;
    if (!g_wf.iface[0]) {
        DIR *d = opendir("/sys/class/net");
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (de->d_name[0] == '.') continue;
                char p[320];
                snprintf(p, sizeof(p), "/sys/class/net/%s/wireless", de->d_name);
                if (access(p, F_OK) == 0) {
                    snprintf(g_wf.iface, sizeof(g_wf.iface), "%.31s", de->d_name);
                    break;
                }
            }
            closedir(d);
        }
    }
    if (!g_wf.iface[0]) {
        snprintf(g_wf.hw_label, sizeof(g_wf.hw_label), "No Wi-Fi adapter");
        return;
    }
    char p[256], ven[32] = "", dev[32] = "", sven[32] = "", sdev[32] = "";
    snprintf(p, sizeof(p), "/sys/class/net/%s/device/vendor", g_wf.iface);
    bool has_pci = wf_read_trim(p, ven, sizeof(ven));
    snprintf(p, sizeof(p), "/sys/class/net/%s/device/device", g_wf.iface);
    has_pci = has_pci && wf_read_trim(p, dev, sizeof(dev));
    if (!has_pci) {
        char prod[96] = "";
        snprintf(p, sizeof(p), "/sys/class/net/%s/device/../product", g_wf.iface);
        if (wf_read_trim(p, prod, sizeof(prod)))
            snprintf(g_wf.hw_label, sizeof(g_wf.hw_label), "%s \u00b7 %s", g_wf.iface, prod);
        else
            snprintf(g_wf.hw_label, sizeof(g_wf.hw_label), "%s", g_wf.iface);
        return;
    }
    wf_strip_0x(ven); wf_strip_0x(dev);
    snprintf(p, sizeof(p), "/sys/class/net/%s/device/subsystem_vendor", g_wf.iface);
    if (wf_read_trim(p, sven, sizeof(sven))) wf_strip_0x(sven);
    snprintf(p, sizeof(p), "/sys/class/net/%s/device/subsystem_device", g_wf.iface);
    if (wf_read_trim(p, sdev, sizeof(sdev))) wf_strip_0x(sdev);

    char model[128] = "", sub[128] = "";
    FILE *pf = fopen("/usr/share/hwdata/pci.ids", "r");
    if (pf) {
        char line[512];
        bool in_v = false, in_d = false;
        size_t vl = strlen(ven), dl = strlen(dev);
        while (fgets(line, sizeof(line), pf)) {
            if (line[0] == '#' || line[0] == '\n') continue;
            if (line[0] == 'C' && line[1] == ' ') break;
            if (line[0] != '\t') {
                if (in_d) break;
                in_v = (vl > 0 && strncmp(line, ven, vl) == 0 && line[vl] == ' ');
                in_d = false;
            } else if (in_v && line[1] != '\t') {
                if (in_d) break;
                char *q = line + 1;
                if (dl > 0 && strncmp(q, dev, dl) == 0 && q[dl] == ' ') {
                    q += dl;
                    while (*q == ' ' || *q == '\t') q++;
                    size_t n = strlen(q);
                    while (n > 0 && (q[n - 1] == '\n' || q[n - 1] == '\r')) q[--n] = 0;
                    snprintf(model, sizeof(model), "%.127s", q);
                    in_d = true;
                }
            } else if (in_d && line[1] == '\t' && sven[0] && sdev[0]) {
                char *q = line + 2, pair[32];
                snprintf(pair, sizeof(pair), "%s %s", sven, sdev);
                size_t pl = strlen(pair);
                if (strncmp(q, pair, pl) == 0 && q[pl] == ' ') {
                    q += pl;
                    while (*q == ' ' || *q == '\t') q++;
                    size_t n = strlen(q);
                    while (n > 0 && (q[n - 1] == '\n' || q[n - 1] == '\r')) q[--n] = 0;
                    snprintf(sub, sizeof(sub), "%.127s", q);
                    break;
                }
            }
        }
        fclose(pf);
    }
    const char *best = sub[0] ? sub : model;
    if (best[0]) snprintf(g_wf.hw_label, sizeof(g_wf.hw_label), "%s \u00b7 %s", g_wf.iface, best);
    else snprintf(g_wf.hw_label, sizeof(g_wf.hw_label), "%s", g_wf.iface);
}

static bool wf_portal_needed(void) {
    return g_wf.portal == WF_PORTAL_REQUIRED;
}

static void wf_reap_abandoned(void) {
    int out = 0;
    for (int i = 0; i < g_wf.n_reap_pids; i++) {
        pid_t pid = g_wf.reap_pids[i];
        if (pid <= 0) continue;
        int st = 0;
        pid_t wr = waitpid(pid, &st, WNOHANG);
        if (wr == 0) {
            g_wf.reap_pids[out++] = pid;
        }
    }
    g_wf.n_reap_pids = out;
}

static void wf_track_reap_pid(pid_t pid) {
    if (pid <= 0) return;
    wf_reap_abandoned();
    int st = 0;
    pid_t wr = waitpid(pid, &st, WNOHANG);
    if (wr != 0) return;
    if (g_wf.n_reap_pids < (int)(sizeof(g_wf.reap_pids) / sizeof(g_wf.reap_pids[0]))) {
        g_wf.reap_pids[g_wf.n_reap_pids++] = pid;
    }
}

static void wf_job_stop(int slot) {
    WfJob *j = &g_wf.job[slot];
    if (j->fd >= 0) {
        /* Closing stdout pipe triggers POLLERR in fioren-wifictl's caller_pipe_closed()
         * so privileged root helpers abort cleanly without requiring kill(). */
        close(j->fd);
        j->fd = -1;
    }
    if (j->pid > 0) {
        int st = 0;
        pid_t wr = waitpid(j->pid, &st, WNOHANG);
        if (wr == 0) {
            /* Best-effort SIGTERM; expected to fail with EPERM for setuid doas children.
             * Never block on waitpid(..., 0) on the Wayland event loop thread. */
            (void)kill(j->pid, SIGTERM);
            wf_track_reap_pid(j->pid);
        }
        j->pid = -1;
    }
    j->kind = 0;
    j->start_ts = 0.0;
    j->len = 0;
    j->buf[0] = 0;
}

static bool wf_spawn(int slot, int kind, const char *arg1, const char *arg2, const char *stdin_data) {
    if (slot < 0 || slot > 1) return false;
    if (slot == 0 && g_wf.job[0].fd >= 0) return false;
    if (slot == 1 && g_wf.job[1].fd >= 0) wf_job_stop(1);

    int outp[2], inp[2] = { -1, -1 };
    if (pipe2(outp, O_CLOEXEC) < 0) return false;
    if (stdin_data && pipe2(inp, O_CLOEXEC) < 0) {
        close(outp[0]); close(outp[1]);
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(outp[0]); close(outp[1]);
        if (inp[0] >= 0) { close(inp[0]); close(inp[1]); }
        return false;
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        /* Move pipe ends above stdio fds 0/1/2 before dup2 so closed stdio never collides. */
        int wfd = outp[1];
        if (wfd <= STDERR_FILENO) {
            wfd = fcntl(wfd, F_DUPFD_CLOEXEC, 3);
            if (wfd < 0) _exit(127);
        }
        if (stdin_data) {
            int rfd = inp[0];
            if (rfd <= STDERR_FILENO) {
                rfd = fcntl(rfd, F_DUPFD_CLOEXEC, 3);
                if (rfd < 0) _exit(127);
            }
            dup2(rfd, STDIN_FILENO);
            if (rfd > STDERR_FILENO) close(rfd);
            if (inp[0] > STDERR_FILENO && inp[0] != rfd) close(inp[0]);
            if (inp[1] > STDERR_FILENO) close(inp[1]);
        } else {
            int dn = open("/dev/null", O_RDONLY);
            if (dn >= 0) {
                if (dn != STDIN_FILENO) dup2(dn, STDIN_FILENO);
                if (dn > STDERR_FILENO) close(dn);
            }
        }
        dup2(wfd, STDOUT_FILENO);
        dup2(wfd, STDERR_FILENO);
        if (wfd > STDERR_FILENO) close(wfd);
        if (outp[0] > STDERR_FILENO) close(outp[0]);
        if (outp[1] > STDERR_FILENO && outp[1] != wfd) close(outp[1]);
        char *argv[6];
        int ac = 0;
        argv[ac++] = "doas";
        argv[ac++] = "-n";
        argv[ac++] = WF_BIN;
        argv[ac++] = (char *)arg1;
        if (arg2 && arg2[0]) argv[ac++] = (char *)arg2;
        argv[ac] = NULL;
        execvp("doas", argv);
        _exit(127);
    }

    close(outp[1]);
    if (stdin_data) {
        close(inp[0]);
        size_t slen = strlen(stdin_data), off = 0;
        while (off < slen) {
            ssize_t w = write(inp[1], stdin_data + off, slen - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (w == 0) break;
            off += (size_t)w;
        }
        close(inp[1]);
    }
    int fl = fcntl(outp[0], F_GETFL, 0);
    fcntl(outp[0], F_SETFL, fl | O_NONBLOCK);
    WfJob *j = &g_wf.job[slot];
    j->fd = outp[0];
    j->pid = pid;
    j->kind = kind;
    j->start_ts = anim_now_sec();
    j->len = 0;
    j->buf[0] = 0;
    return true;
}

static void wf_refresh_all(void) {
    if (g_wf.job[0].fd >= 0) {
        g_wf.need_list_after_status = true;
        return;
    }
    g_wf.need_list_after_status = true;
    wf_spawn(0, 1, "status", NULL, NULL);
}

static void wf_open_portal_browser(void) {
    const char *url = g_wf.portal_url[0] ? g_wf.portal_url
                    : (g_wf.opt114_url[0] ? g_wf.opt114_url : "http://neverssl.com");
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)
        url = "http://neverssl.com";
    const char *home = getenv("HOME");
    char fk_wrap[384] = "";
    if (home && home[0])
        snprintf(fk_wrap, sizeof(fk_wrap), "%s/.local/bin/falkon", home);
    if (fk_wrap[0] && access(fk_wrap, X_OK) == 0) {
        char *const argv[] = { fk_wrap, "--new-window", (char *)url, NULL };
        spawn_argv_detached(argv);
    } else if (access("/usr/local/bin/xdg-open", X_OK) == 0) {
        char *const argv[] = { "/usr/local/bin/xdg-open", (char *)url, NULL };
        spawn_argv_detached(argv);
    } else {
        char *const argv[] = { "falkon", "--new-window", (char *)url, NULL };
        spawn_argv_detached(argv);
    }
    double now = anim_now_sec();
    g_wf.recheck_at[0] = now + 4.0;
    g_wf.recheck_at[1] = now + 10.0;
    g_wf.recheck_at[2] = now + 20.0;
    g_wf.recheck_idx = 0;
}

static void wf_copy_text(const char *txt) {
    if (!txt || !txt[0]) return;
    int pf[2];
    if (pipe2(pf, O_CLOEXEC) < 0) return;
    /* Double-fork so wl-copy stays alive as selection owner without leaving zombies. */
    pid_t pid = fork();
    if (pid < 0) {
        close(pf[0]); close(pf[1]);
        return;
    }
    if (pid == 0) {
        pid_t gp = fork();
        if (gp == 0) {
            setsid();
            signal(SIGPIPE, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            int rfd = pf[0];
            if (rfd <= STDERR_FILENO) {
                rfd = fcntl(rfd, F_DUPFD_CLOEXEC, 3);
                if (rfd < 0) _exit(127);
            }
            dup2(rfd, STDIN_FILENO);
            if (rfd > STDERR_FILENO) close(rfd);
            if (pf[0] > STDERR_FILENO && pf[0] != rfd) close(pf[0]);
            if (pf[1] > STDERR_FILENO) close(pf[1]);
            int dn = open("/dev/null", O_WRONLY);
            if (dn >= 0) {
                if (dn != STDOUT_FILENO) dup2(dn, STDOUT_FILENO);
                if (dn != STDERR_FILENO) dup2(dn, STDERR_FILENO);
                if (dn > STDERR_FILENO) close(dn);
            }
            char *const argv[] = { "wl-copy", NULL };
            execvp("wl-copy", argv);
            _exit(127);
        }
        _exit(0);
    }
    close(pf[0]);
    size_t n = strlen(txt), off = 0;
    while (off < n) {
        ssize_t wr = write(pf[1], txt + off, n - off);
        if (wr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (wr == 0) break;
        off += (size_t)wr;
    }
    close(pf[1]);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static void wf_paste_into(char *dst, size_t cap) {
    char buf[256] = "";
    ssize_t r = 0;

    /* Avoid Wayland self-deadlock when fioren-bar itself owns the current clipboard
     * selection (wl-paste would wait on our Wayland loop while we block waiting on it). */
    if (g_clip_src != NULL && g_clip_src_path[0]) {
        if (strncmp(g_clip_src_mime, "text/", 5) != 0)
            return;
        int fd = open(g_clip_src_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) return;
        r = read(fd, buf, sizeof(buf) - 1);
        close(fd);
    } else {
        char *const argv[] = { "wl-paste", "--no-newline", NULL };
        if (run_cmd_capture_timeout(argv, buf, sizeof(buf), 400))
            r = (ssize_t)strlen(buf);
    }
    if (r > 0) {
        buf[r] = 0;
        for (ssize_t i = 0; i < r; i++) {
            if (buf[i] == '\n' || buf[i] == '\r') { buf[i] = 0; break; }
        }
        size_t dl = strlen(dst);
        if (dl + 1 < cap) {
            snprintf(dst + dl, cap - dl, "%s", buf);
            g_dirty = true;
        }
    }
}

static void wf_parse_status(const char *buf) {
    bool prev_portal = (g_wf.portal == WF_PORTAL_REQUIRED);
    char copy[8192];
    snprintf(copy, sizeof(copy), "%s", buf);
    char *line = copy;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *eq = strchr(line, '=');
        if (eq) {
            *eq++ = 0;
            if (!strcmp(line, "iface")) snprintf(g_wf.iface, sizeof(g_wf.iface), "%.31s", eq);
            else if (!strcmp(line, "label") && eq[0]) snprintf(g_wf.hw_label, sizeof(g_wf.hw_label), "%.191s", eq);
            else if (!strcmp(line, "rfkill")) snprintf(g_wf.rfkill, sizeof(g_wf.rfkill), "%.15s", eq);
            else if (!strcmp(line, "wpa_ok")) g_wf.wpa_ok = (eq[0] == '1');
            else if (!strcmp(line, "eth_iface")) snprintf(g_wf.eth_iface, sizeof(g_wf.eth_iface), "%.31s", eq);
            else if (!strcmp(line, "eth_up")) g_wf.eth_up = (eq[0] == '1');
            else if (!strcmp(line, "eth_ip")) snprintf(g_wf.eth_ip, sizeof(g_wf.eth_ip), "%.31s", eq);
            else if (!strcmp(line, "state")) snprintf(g_wf.state, sizeof(g_wf.state), "%.31s", eq);
            else if (!strcmp(line, "ssid")) snprintf(g_wf.ssid, sizeof(g_wf.ssid), "%.64s", eq);
            else if (!strcmp(line, "bssid")) snprintf(g_wf.bssid, sizeof(g_wf.bssid), "%.23s", eq);
            else if (!strcmp(line, "freq")) g_wf.freq = atoi(eq);
            else if (!strcmp(line, "channel")) g_wf.channel = atoi(eq);
            else if (!strcmp(line, "band")) snprintf(g_wf.band, sizeof(g_wf.band), "%.15s", eq);
            else if (!strcmp(line, "width")) snprintf(g_wf.width, sizeof(g_wf.width), "%.19s", eq);
            else if (!strcmp(line, "rssi")) g_wf.rssi = atoi(eq);
            else if (!strcmp(line, "link_mbps")) g_wf.link_mbps = atoi(eq);
            else if (!strcmp(line, "wifi_gen")) snprintf(g_wf.wifi_gen, sizeof(g_wf.wifi_gen), "%.19s", eq);
            else if (!strcmp(line, "security")) snprintf(g_wf.security, sizeof(g_wf.security), "%.15s", eq);
            else if (!strcmp(line, "ip4")) snprintf(g_wf.ip4, sizeof(g_wf.ip4), "%.31s", eq);
            else if (!strcmp(line, "gw")) snprintf(g_wf.gw, sizeof(g_wf.gw), "%.31s", eq);
            else if (!strcmp(line, "dns")) snprintf(g_wf.dns, sizeof(g_wf.dns), "%.127s", eq);
            else if (!strcmp(line, "mac")) snprintf(g_wf.mac, sizeof(g_wf.mac), "%.31s", eq);
            else if (!strcmp(line, "mac_mode")) snprintf(g_wf.mac_mode, sizeof(g_wf.mac_mode), "%.11s", eq);
            else if (!strcmp(line, "net_id")) g_wf.net_id = eq[0] ? atoi(eq) : -1;
            else if (!strcmp(line, "portal_state")) {
                if (!strcmp(eq, "online")) g_wf.portal = WF_PORTAL_ONLINE;
                else if (!strcmp(eq, "portal")) g_wf.portal = WF_PORTAL_REQUIRED;
                else if (!strcmp(eq, "no_internet")) g_wf.portal = WF_PORTAL_NO_INET;
                else g_wf.portal = WF_PORTAL_UNKNOWN;
            } else if (!strcmp(line, "portal_url")) snprintf(g_wf.portal_url, sizeof(g_wf.portal_url), "%.255s", eq);
            else if (!strcmp(line, "opt114_url")) snprintf(g_wf.opt114_url, sizeof(g_wf.opt114_url), "%.255s", eq);
            else if (!strcmp(line, "last_err")) snprintf(g_wf.last_err, sizeof(g_wf.last_err), "%.23s", eq);
            else if (!strcmp(line, "last_err_detail")) snprintf(g_wf.last_err_detail, sizeof(g_wf.last_err_detail), "%.159s", eq);
        }
        if (!nl) break;
        line = nl + 1;
    }
    if (g_wf.portal == WF_PORTAL_ONLINE) {
        g_wf.portal_notified = false;
        g_wf.recheck_idx = 3;
        g_wf.probe_fail_count = 0;
        g_wf.next_probe_ts = 0.0;
    } else if (g_wf.portal == WF_PORTAL_REQUIRED && !prev_portal && !g_wf.portal_notified) {
        g_wf.portal_notified = true;
        nt_push_internal("Network", "Sign-in required",
                         g_wf.portal_url[0] ? g_wf.portal_url : g_wf.ssid, 1, 7000);
    }
    if (strcmp(g_wf.ssid, g_wf.last_probe_ssid) != 0) {
        snprintf(g_wf.last_probe_ssid, sizeof(g_wf.last_probe_ssid), "%.64s", g_wf.ssid);
        g_wf.probe_fail_count = 0;
        g_wf.next_probe_ts = 0.0;
    }
    if (g_wf.ssid[0]) {
        snprintf(g_cc_wifi_ssid, sizeof(g_cc_wifi_ssid), "%.63s", g_wf.ssid);
        if (!strcmp(g_wf.state, "COMPLETED")) {
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
        }
    }
}

static void wf_parse_list(const char *buf) {
    g_wf.nnets = 0;
    g_wf.nsaved = 0;
    char *copy = strdup(buf ? buf : "");
    if (!copy) return;
    char *line = copy;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (!strncmp(line, "NET\t", 4) && g_wf.nnets < WF_MAX_NETS) {
            char *cols[11] = {0};
            cols[0] = line + 4;
            int ci = 1;
            for (char *p = cols[0]; *p && ci < 11; p++) {
                if (*p == '\t') { *p = 0; cols[ci++] = p + 1; }
            }
            if (ci >= 10) {
                bool conn = (cols[8][0] == '1');
                WfNet *n = &g_wf.nets[g_wf.nnets++];
                memset(n, 0, sizeof(*n));
                snprintf(n->ssid, sizeof(n->ssid), "%.64s", cols[0]);
                snprintf(n->bssid, sizeof(n->bssid), "%.23s", cols[1]);
                n->rssi = atoi(cols[2]);
                n->freq = atoi(cols[3]);
                n->channel = atoi(cols[4]);
                snprintf(n->bands, sizeof(n->bands), "%.19s", cols[5]);
                snprintf(n->sec, sizeof(n->sec), "%.15s", cols[6]);
                n->saved_id = atoi(cols[7]);
                n->connected = conn;
                n->autoconnect = (ci >= 11 ? cols[10][0] == '1' : true);
            }
        } else if (!strncmp(line, "SAVED\t", 6) && g_wf.nsaved < WF_MAX_SAVED) {
            char *cols[19] = {0};
            cols[0] = line + 6;
            int ci = 1;
            for (char *p = cols[0]; *p && ci < 19; p++) {
                if (*p == '\t') { *p = 0; cols[ci++] = p + 1; }
            }
            if (ci >= 12) {
                WfSaved *s = &g_wf.saved[g_wf.nsaved++];
                memset(s, 0, sizeof(*s));
                s->id = atoi(cols[0]);
                snprintf(s->ssid, sizeof(s->ssid), "%.64s", cols[1]);
                snprintf(s->sec, sizeof(s->sec), "%.15s", cols[2]);
                s->disabled = (cols[3][0] == '1');
                s->autoconnect = (cols[4][0] == '1');
                snprintf(s->mac_mode, sizeof(s->mac_mode), "%.11s", cols[5]);
                snprintf(s->ip_mode, sizeof(s->ip_mode), "%.11s", cols[6]);
                snprintf(s->ip4, sizeof(s->ip4), "%.31s", cols[7]);
                snprintf(s->gw, sizeof(s->gw), "%.31s", cols[8]);
                snprintf(s->dns, sizeof(s->dns), "%.95s", cols[9]);
                snprintf(s->band_pref, sizeof(s->band_pref), "%.11s", cols[10]);
                s->hidden = (cols[11][0] == '1');
                if (ci >= 13) snprintf(s->eap, sizeof(s->eap), "%.15s", cols[12]);
                if (ci >= 14) snprintf(s->phase2, sizeof(s->phase2), "%.15s", cols[13]);
                if (ci >= 15) snprintf(s->identity, sizeof(s->identity), "%.127s", cols[14]);
                if (ci >= 16) snprintf(s->anon_id, sizeof(s->anon_id), "%.127s", cols[15]);
                if (ci >= 17) snprintf(s->domain_match, sizeof(s->domain_match), "%.127s", cols[16]);
                if (ci >= 18) snprintf(s->ca_mode, sizeof(s->ca_mode), "%.15s", cols[17]);
                if (ci >= 19) snprintf(s->ca_path, sizeof(s->ca_path), "%.255s", cols[18]);
            }
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(copy);
    if (g_wf.sel >= g_wf.nnets) g_wf.sel = g_wf.nnets > 0 ? g_wf.nnets - 1 : 0;
    if (g_wf.saved_sel >= g_wf.nsaved) g_wf.saved_sel = g_wf.nsaved > 0 ? g_wf.nsaved - 1 : 0;
    int max_sc = g_wf.nnets > 6 ? g_wf.nnets - 6 : 0;
    if (g_wf.scroll > max_sc) g_wf.scroll = max_sc;
    if (g_wf.scroll < 0) g_wf.scroll = 0;
    int max_ssc = g_wf.nsaved > 5 ? g_wf.nsaved - 5 : 0;
    if (g_wf.saved_scroll > max_ssc) g_wf.saved_scroll = max_ssc;
    if (g_wf.saved_scroll < 0) g_wf.saved_scroll = 0;
}

static void wf_handle_action_line(const char *line) {
    if (!strncmp(line, "EVENT\t", 6)) {
        const char *ev = line + 6;
        const char *tab = strchr(ev, '\t');
        char kind[32], detail[256] = "";
        size_t kl = tab ? (size_t)(tab - ev) : strlen(ev);
        if (kl >= sizeof(kind)) kl = sizeof(kind) - 1;
        memcpy(kind, ev, kl);
        kind[kl] = 0;
        if (tab) snprintf(detail, sizeof(detail), "%.255s", tab + 1);

        if (!strcmp(kind, "connecting")) {
            g_wf.connecting = true;
            if (detail[0]) snprintf(g_wf.target_ssid, sizeof(g_wf.target_ssid), "%.64s", detail);
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Connecting...");
        } else if (!strcmp(kind, "connected")) {
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            g_wf.status_msg[0] = 0;
            snprintf(g_wf.last_err, sizeof(g_wf.last_err), "none");
            if (detail[0]) {
                snprintf(g_wf.ssid, sizeof(g_wf.ssid), "%.64s", detail);
                snprintf(g_wf.state, sizeof(g_wf.state), "COMPLETED");
                snprintf(g_cc_wifi_ssid, sizeof(g_cc_wifi_ssid), "%.63s", detail);
                for (int i = 0; i < g_wf.nnets; i++)
                    g_wf.nets[i].connected = (strcmp(g_wf.nets[i].ssid, detail) == 0);
            }
            wf_set_view(WF_VIEW_LIST, -1);
            wf_refresh_all();
            g_wf.need_refresh_after_action = true;
        } else if (!strcmp(kind, "online")) {
            g_wf.portal = WF_PORTAL_ONLINE;
            g_wf.portal_url[0] = 0;
            g_wf.portal_notified = false;
            g_wf.recheck_idx = 3;
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            wf_set_view(WF_VIEW_LIST, -1);
            g_wf.need_refresh_after_action = true;
        } else if (!strcmp(kind, "portal")) {
            bool was = (g_wf.portal == WF_PORTAL_REQUIRED);
            g_wf.portal = WF_PORTAL_REQUIRED;
            snprintf(g_wf.portal_url, sizeof(g_wf.portal_url), "%.255s", detail);
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            wf_set_view(WF_VIEW_LIST, -1);
            if (!was) {
                g_wf.portal_notified = true;
                nt_push_internal("Network", "Sign-in required",
                                 detail[0] ? detail : g_wf.ssid, 1, 7000);
            }
            g_wf.need_refresh_after_action = true;
        } else if (!strcmp(kind, "no_internet")) {
            g_wf.portal = WF_PORTAL_NO_INET;
            g_wf.connecting = false;
            g_wf.probe_fail_count++;
            double backoff = (g_wf.probe_fail_count == 1) ? 10.0 : 25.0;
            g_wf.next_probe_ts = anim_now_sec() + backoff;
            g_wf.need_refresh_after_action = true;
        } else if (!strcmp(kind, "wrong_key") || !strcmp(kind, "cert_err") ||
                   !strcmp(kind, "eap_fail") || !strcmp(kind, "assoc_reject") ||
                   !strcmp(kind, "not_found") || !strcmp(kind, "timeout") ||
                   !strcmp(kind, "dhcp_timeout") || !strcmp(kind, "select_failed")) {
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            snprintf(g_wf.last_err, sizeof(g_wf.last_err), "%.23s", kind);
            snprintf(g_wf.last_err_detail, sizeof(g_wf.last_err_detail), "%.159s", detail);
            snprintf(g_wf.err_ssid, sizeof(g_wf.err_ssid), "%.64s", g_wf.f_ssid[0] ? g_wf.f_ssid : g_wf.ssid);
            g_wf.err_pw[0] = 0;
            if (!strcmp(kind, "dhcp_timeout"))
                snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Connected, DHCP timed out");
            else if (!strcmp(kind, "select_failed"))
                snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Failed to select network");
            else if (!strcmp(kind, "timeout"))
                snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Connection timed out");
            else if (!strcmp(kind, "assoc_reject"))
                snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Rejected by access point");
            else if (!strcmp(kind, "not_found"))
                snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Network out of range");
            else if (!strcmp(kind, "eap_fail"))
                snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "802.1X authentication failed");
            else
                g_wf.status_msg[0] = 0;
            if (!strcmp(kind, "wrong_key") || !strcmp(kind, "cert_err")) {
                wf_set_view(WF_VIEW_DETAILS, 1);
                g_wf.err_focus = (!strcmp(kind, "wrong_key"));
            }
        } else if (!strcmp(kind, "wpa_socket_missing") || !strcmp(kind, "wpa_disconnected")) {
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            if (!strcmp(kind, "wpa_socket_missing")) g_wf.wpa_ok = false;
            snprintf(g_wf.last_err, sizeof(g_wf.last_err), "wpa_err");
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "%s",
                     detail[0] ? detail : "wpa_supplicant unavailable");
        } else if (!strcmp(kind, "wpa_busy")) {
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Wi-Fi busy, retry shortly");
        } else if (!strcmp(kind, "invalid_ssid")) {
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Invalid network name (SSID)");
        } else if (!strcmp(kind, "add_failed")) {
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Failed to save network profile");
        } else if (!strcmp(kind, "no_adapter")) {
            g_wf.connecting = false;
            g_wf.scanning = false;
            g_wf.target_ssid[0] = 0;
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "No Wi-Fi adapter detected");
        } else if (!strcmp(kind, "rfkill_hard")) {
            g_wf.connecting = false;
            g_wf.scanning = false;
            g_wf.target_ssid[0] = 0;
            snprintf(g_wf.rfkill, sizeof(g_wf.rfkill), "hard");
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Hardware Wi-Fi switch is off");
        } else if (!strcmp(kind, "rfkill_soft")) {
            g_wf.connecting = false;
            g_wf.scanning = false;
            g_wf.target_ssid[0] = 0;
            snprintf(g_wf.rfkill, sizeof(g_wf.rfkill), "soft");
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Wi-Fi is turned off");
        }
    } else if (!strncmp(line, "ERR\t", 4)) {
        const char *ev = line + 4;
        const char *tab = strchr(ev, '\t');
        char kind[32], detail[160] = "";
        size_t kl = tab ? (size_t)(tab - ev) : strlen(ev);
        if (kl >= sizeof(kind)) kl = sizeof(kind) - 1;
        memcpy(kind, ev, kl);
        kind[kl] = 0;
        if (tab) snprintf(detail, sizeof(detail), "%.159s", tab + 1);

        g_wf.connecting = false;
        g_wf.scanning = false;
        g_wf.target_ssid[0] = 0;
        if (!strcmp(kind, "wpa_socket_missing")) {
            g_wf.wpa_ok = false;
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "wpa_supplicant unavailable");
        } else if (!strcmp(kind, "no_adapter")) {
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "No Wi-Fi adapter detected");
        } else if (!strcmp(kind, "rfkill_hard")) {
            snprintf(g_wf.rfkill, sizeof(g_wf.rfkill), "hard");
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Hardware Wi-Fi switch is off");
        } else if (!strcmp(kind, "rfkill_soft")) {
            snprintf(g_wf.rfkill, sizeof(g_wf.rfkill), "soft");
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Wi-Fi is turned off");
        } else if (!strcmp(kind, "wpa_busy")) {
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Wi-Fi busy, retry shortly");
        } else if (!strcmp(kind, "scan_failed")) {
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "%s",
                     detail[0] ? detail : "Wi-Fi scan failed");
        } else if (!strcmp(kind, "rfkill_failed")) {
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Failed to toggle Wi-Fi radio");
        } else if (!strcmp(kind, "invalid_dns")) {
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Invalid DNS address");
        } else {
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "%s",
                     detail[0] ? detail : "Wi-Fi operation failed");
        }
    } else if (!strncmp(line, "STATE\t", 6)) {
        const char *st = line + 6;
        const char *tab = strchr(st, '\t');
        char kind[24], url[256] = "";
        size_t kl = tab ? (size_t)(tab - st) : strlen(st);
        if (kl >= sizeof(kind)) kl = sizeof(kind) - 1;
        memcpy(kind, st, kl);
        kind[kl] = 0;
        if (tab) snprintf(url, sizeof(url), "%.255s", tab + 1);
        if (!strcmp(kind, "online")) {
            g_wf.portal = WF_PORTAL_ONLINE;
            g_wf.portal_url[0] = 0;
            g_wf.portal_notified = false;
            g_wf.recheck_idx = 3;
            g_wf.probe_fail_count = 0;
            g_wf.next_probe_ts = 0.0;
        } else if (!strcmp(kind, "portal")) {
            g_wf.portal = WF_PORTAL_REQUIRED;
            snprintf(g_wf.portal_url, sizeof(g_wf.portal_url), "%.255s", url);
            g_wf.probe_fail_count = 0;
        } else if (!strcmp(kind, "no_internet")) {
            g_wf.portal = WF_PORTAL_NO_INET;
            g_wf.probe_fail_count++;
            double backoff = (g_wf.probe_fail_count == 1) ? 10.0 : 25.0;
            g_wf.next_probe_ts = anim_now_sec() + backoff;
        }
    }
    g_dirty = true;
}

static int wf_fill_pollfds(struct pollfd *pfds, int maxn, int out_slot[2]) {
    int n = 0;
    for (int i = 0; i < 2; i++) {
        out_slot[i] = -1;
        if (g_wf.job[i].fd >= 0 && n < maxn) {
            out_slot[i] = n;
            pfds[n++] = (struct pollfd){ .fd = g_wf.job[i].fd, .events = POLLIN };
        }
    }
    return n;
}

static void wf_job_read(int slot) {
    WfJob *j = &g_wf.job[slot];
    if (j->fd < 0) return;
    char tmp[4096];
    ssize_t r;
    bool eof = false;
    while ((r = read(j->fd, tmp, sizeof(tmp))) > 0) {
        size_t copy = (size_t)r;
        if (j->len + copy >= sizeof(j->buf) - 1)
            copy = sizeof(j->buf) - 1 - j->len;
        if (copy > 0) {
            memcpy(j->buf + j->len, tmp, copy);
            j->len += copy;
            j->buf[j->len] = 0;
        }
    }
    if (r == 0) eof = true;
    else if (r < 0 && errno != EAGAIN && errno != EINTR) eof = true;

    if (slot == 1 && (j->kind == 3 || j->kind == 4)) {
        char *nl;
        while ((nl = strchr(j->buf, '\n')) != NULL) {
            *nl = 0;
            if (j->buf[0]) wf_handle_action_line(j->buf);
            size_t rest = strlen(nl + 1);
            memmove(j->buf, nl + 1, rest + 1);
            j->len = rest;
        }
    }

    if (!eof) return;

    int kind = j->kind;
    int st = 0;
    pid_t pid = j->pid;
    close(j->fd);
    j->fd = -1;
    j->pid = -1;
    j->kind = 0;
    j->start_ts = 0.0;

    int rc = 0;
    bool have_rc = false;
    if (pid > 0) {
        pid_t wr = waitpid(pid, &st, WNOHANG);
        if (wr == 0) {
            /* Pipe EOF typically races process exit by <1ms; wait at most 5ms non-blocking. */
            for (int k = 0; k < 5 && wr == 0; k++) {
                struct timespec ts = { 0, 1000000 }; /* 1 ms */
                nanosleep(&ts, NULL);
                wr = waitpid(pid, &st, WNOHANG);
            }
        }
        if (wr == pid) {
            rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            have_rc = true;
        } else if (wr == 0) {
            wf_track_reap_pid(pid);
        }
    }

    if ((have_rc && rc == 127) || strstr(j->buf, "doas: Authentication failed") ||
        strstr(j->buf, "doas: Operation not permitted")) {
        g_wf.doas_err = true;
        g_wf.connecting = false;
        g_wf.scanning = false;
        snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Run doas setup for fioren-wifictl");
        g_dirty = true;
        j->len = 0; j->buf[0] = 0;
        return;
    }
    g_wf.doas_err = false;

    if (kind == 1) {
        if (strstr(j->buf, "iface=") != NULL) {
            wf_parse_status(j->buf);
        } else if (!strncmp(j->buf, "ERR\t", 4)) {
            char *nl = strchr(j->buf, '\n');
            if (nl) *nl = 0;
            wf_handle_action_line(j->buf);
        }
        if (g_wf.need_list_after_status) {
            g_wf.need_list_after_status = false;
            j->len = 0; j->buf[0] = 0;
            wf_spawn(0, 2, "list", NULL, NULL);
            g_dirty = true;
            return;
        }
    } else if (kind == 2) {
        /* Preserve existing network list when list command returns an error instead of wiping UI. */
        if (!strncmp(j->buf, "ERR\t", 4)) {
            char *nl = strchr(j->buf, '\n');
            if (nl) *nl = 0;
            wf_handle_action_line(j->buf);
        } else if (!(have_rc && rc != 0 && !strstr(j->buf, "NET\t") && !strstr(j->buf, "SAVED\t"))) {
            wf_parse_list(j->buf);
        }
        g_wf.scanning = false;
    } else if (kind == 3 || kind == 4 || kind == 5) {
        char *line = j->buf;
        while (*line) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            if (*line) wf_handle_action_line(line);
            if (!nl) break;
            line = nl + 1;
        }
        if (kind == 3 && g_wf.connecting) {
            g_wf.connecting = false;
            g_wf.target_ssid[0] = 0;
            if (have_rc && rc != 0) {
                snprintf(g_wf.last_err, sizeof(g_wf.last_err), "connect_err");
                snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Wi-Fi connection failed");
            }
        }
        if (kind == 5 && have_rc && rc != 0 && !g_wf.status_msg[0]) {
            snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Wi-Fi action failed");
            g_wf.scanning = false;
        }
        g_wf.need_refresh_after_action = true;
    }
    j->len = 0;
    j->buf[0] = 0;
    if (g_wf.need_refresh_after_action && g_wf.job[0].fd < 0) {
        g_wf.need_refresh_after_action = false;
        wf_refresh_all();
    }
    g_dirty = true;
}

static void wf_tick(void) {
    /* Always reap abandoned children and enforce job watchdogs even when popup is closed. */
    wf_reap_abandoned();
    double now = anim_now_sec();

    for (int s = 0; s < 2; s++) {
        WfJob *j = &g_wf.job[s];
        if (j->fd < 0 || j->start_ts <= 0.0) continue;
        double limit = (s == 0) ? 8.0
                     : (j->kind == 3 ? 30.0 : (j->kind == 4 ? 12.0 : 10.0));
        if (now - j->start_ts >= limit) {
            int timed_kind = j->kind;
            wf_job_stop(s);
            if (s == 0) {
                g_wf.scanning = false;
                g_wf.need_list_after_status = false;
                snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Wi-Fi status timed out");
            } else {
                g_wf.connecting = false;
                g_wf.target_ssid[0] = 0;
                if (timed_kind == 3) {
                    snprintf(g_wf.last_err, sizeof(g_wf.last_err), "timeout");
                    snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Connection timed out");
                } else if (timed_kind == 4) {
                    g_wf.probe_fail_count++;
                    g_wf.next_probe_ts = now + ((g_wf.probe_fail_count == 1) ? 10.0 : 25.0);
                } else {
                    g_wf.scanning = false;
                    snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Wi-Fi action timed out");
                }
            }
            g_dirty = true;
        }
    }

    if (!g_ln_open || g_ln_mode != 6) {
        if (g_wf.f_psk[0] || g_wf.f_pass[0] || g_wf.err_pw[0])
            wf_wipe_secrets();
        return;
    }

    if (g_wf.scanning && g_wf.job[0].fd < 0 && g_wf.job[1].fd < 0) {
        g_wf.scanning = false;
        g_dirty = true;
    }

    if (g_wf.recheck_idx < 3 && now >= g_wf.recheck_at[g_wf.recheck_idx]) {
        g_wf.recheck_idx++;
        if (g_wf.portal == WF_PORTAL_REQUIRED && g_wf.job[1].fd < 0)
            wf_spawn(1, 4, "probe", NULL, NULL);
    }
    if (!g_wf.connecting && g_wf.job[0].fd < 0 && now - g_wf.last_poll_ts >= 5.0) {
        g_wf.last_poll_ts = now;
        bool want_probe = (!strcmp(g_wf.state, "COMPLETED") && g_wf.ssid[0] &&
                           (g_wf.portal == WF_PORTAL_UNKNOWN || g_wf.portal == WF_PORTAL_NO_INET) &&
                           g_wf.probe_fail_count < 3 && now >= g_wf.next_probe_ts);
        if (want_probe && g_wf.job[1].fd < 0)
            wf_spawn(1, 4, "probe", NULL, NULL);
        else
            wf_spawn(0, 1, "status", NULL, NULL);
    }
}

static void wf_on_open(void) {
    wf_detect_hw_local();
    if (!g_wf.ssid[0] && g_net.type == 1 && g_cc_wifi_ssid[0] &&
        strcmp(g_cc_wifi_ssid, "Offline") != 0 &&
        strcmp(g_cc_wifi_ssid, "Ethernet") != 0 &&
        strcmp(g_cc_wifi_ssid, "Connected") != 0) {
        snprintf(g_wf.ssid, sizeof(g_wf.ssid), "%.64s", g_cc_wifi_ssid);
        snprintf(g_wf.state, sizeof(g_wf.state), "COMPLETED");
    }
    g_wf.view = WF_VIEW_LIST;
    g_wf.view_anim_t0 = anim_now_sec();
    g_wf.view_anim_dir = 1;
    g_wf.hover_row = -1;
    g_wf.hover_saved = -1;
    g_wf.hover_qa = -1;
    g_wf.show_pw = false;
    g_wf.err_show_pw = false;
    g_wf.adv_open = false;
    g_wf.focus_field = 0;
    g_wf.status_msg[0] = 0;
    g_wf.last_poll_ts = anim_now_sec();
    wf_refresh_all();
    g_wf.scanning = wf_spawn(1, 5, "scan", NULL, NULL);
}

static WfSaved *wf_find_saved(const char *ssid) {
    for (int i = 0; i < g_wf.nsaved; i++) {
        if (strcmp(g_wf.saved[i].ssid, ssid) == 0) return &g_wf.saved[i];
    }
    return NULL;
}

static void wf_load_details_for(const char *ssid) {
    memset(g_wf.f_ssid, 0, sizeof(g_wf.f_ssid));
    snprintf(g_wf.f_ssid, sizeof(g_wf.f_ssid), "%.64s", ssid);
    WfSaved *s = wf_find_saved(ssid);
    g_wf.f_saved_id = s ? s->id : -1;
    g_wf.f_autoconnect = s ? s->autoconnect : true;
    g_wf.f_hidden = s ? s->hidden : false;
    snprintf(g_wf.f_band, sizeof(g_wf.f_band), "%s", (s && s->band_pref[0]) ? s->band_pref : "auto");
    snprintf(g_wf.f_mac, sizeof(g_wf.f_mac), "%s", (s && s->mac_mode[0]) ? s->mac_mode : "rand");
    snprintf(g_wf.f_ip_mode, sizeof(g_wf.f_ip_mode), "%s", (s && s->ip_mode[0]) ? s->ip_mode : "dhcp");
    snprintf(g_wf.f_ip4, sizeof(g_wf.f_ip4), "%s", s ? s->ip4 : "");
    snprintf(g_wf.f_gw, sizeof(g_wf.f_gw), "%s", s ? s->gw : "");
    snprintf(g_wf.f_dns, sizeof(g_wf.f_dns), "%s", s ? s->dns : "");
    g_wf.focus_field = 0;
}

static void wf_prepare_saved_connect(const char *ssid, const char *sec, int saved_id) {
    memset(g_wf.f_psk, 0, sizeof(g_wf.f_psk));
    memset(g_wf.f_pass, 0, sizeof(g_wf.f_pass));
    g_wf.f_ident[0] = 0;
    g_wf.f_anon[0] = 0;
    g_wf.f_domain[0] = 0;
    g_wf.f_ca_path[0] = 0;
    WfSaved *s = wf_find_saved(ssid);
    snprintf(g_wf.f_ssid, sizeof(g_wf.f_ssid), "%.64s", ssid);
    snprintf(g_wf.f_sec, sizeof(g_wf.f_sec), "%.15s", (s && s->sec[0]) ? s->sec : (sec ? sec : "WPA2"));
    g_wf.f_saved_id = s ? s->id : saved_id;
    g_wf.f_autoconnect = s ? s->autoconnect : true;
    g_wf.f_hidden = s ? s->hidden : false;
    snprintf(g_wf.f_band, sizeof(g_wf.f_band), "%s", (s && s->band_pref[0]) ? s->band_pref : "auto");
    snprintf(g_wf.f_mac, sizeof(g_wf.f_mac), "%s", (s && s->mac_mode[0]) ? s->mac_mode : "rand");
    snprintf(g_wf.f_ip_mode, sizeof(g_wf.f_ip_mode), "%s", (s && s->ip_mode[0]) ? s->ip_mode : "dhcp");
    snprintf(g_wf.f_ip4, sizeof(g_wf.f_ip4), "%s", s ? s->ip4 : "");
    snprintf(g_wf.f_gw, sizeof(g_wf.f_gw), "%s", s ? s->gw : "");
    snprintf(g_wf.f_dns, sizeof(g_wf.f_dns), "%s", s ? s->dns : "");
    snprintf(g_wf.f_eap, sizeof(g_wf.f_eap), "%s", (s && s->eap[0]) ? s->eap : "PEAP");
    snprintf(g_wf.f_phase2, sizeof(g_wf.f_phase2), "%s", (s && s->phase2[0]) ? s->phase2 : "MSCHAPV2");
    snprintf(g_wf.f_ca_mode, sizeof(g_wf.f_ca_mode), "%s", (s && s->ca_mode[0]) ? s->ca_mode : "system");
}

static void wf_submit_connect(void) {
    char kv[2048];
    const char *sec = g_wf.f_sec;
    if (!strcasecmp(sec, "802.1X")) sec = "eap";
    else if (!strcasecmp(sec, "Open")) sec = "open";
    else if (!strcasecmp(sec, "OWE")) sec = "owe";
    else if (!strcasecmp(sec, "WPA3")) sec = "wpa3";
    else if (!strcasecmp(sec, "WPA2/3")) sec = "wpa2/3";
    else sec = "wpa2";

    /* Quick-connect to an already saved profile without editing credentials:
     * omit optional metadata fields so fioren-wifictl preserves /etc/fioren-wifictl.conf. */
    if (g_wf.f_saved_id >= 0 && !g_wf.f_psk[0] && !g_wf.f_pass[0] && !g_wf.f_ident[0]) {
        snprintf(kv, sizeof(kv), "ssid=%s\nid=%d\nsec=%s\n",
                 g_wf.f_ssid, g_wf.f_saved_id, sec);
    } else {
        if (!strcasecmp(sec, "eap") && !g_wf.f_domain[0] &&
            strcasecmp(g_wf.f_ssid, "eduroam") == 0) {
            char *at = strchr(g_wf.f_ident, '@');
            if (at && at[1]) snprintf(g_wf.f_domain, sizeof(g_wf.f_domain), "%.127s", at + 1);
        }

        snprintf(kv, sizeof(kv),
                 "ssid=%s\nid=%d\nsec=%s\npsk=%s\nhidden=%d\nautoconnect=%d\n"
                 "eap=%s\nphase2=%s\nidentity=%s\npassword=%s\nanon_id=%s\n"
                 "domain_match=%s\nca_mode=%s\nca_path=%s\nuse_nthash=1\n"
                 "mac_mode=%s\nband_pref=%s\nip_mode=%s\nip4=%s\ngw=%s\ndns=%s\n",
                 g_wf.f_ssid, g_wf.f_saved_id, sec, g_wf.f_psk,
                 g_wf.f_hidden ? 1 : 0, g_wf.f_autoconnect ? 1 : 0,
                 g_wf.f_eap[0] ? g_wf.f_eap : "PEAP",
                 g_wf.f_phase2[0] ? g_wf.f_phase2 : "MSCHAPV2",
                 g_wf.f_ident, g_wf.f_pass, g_wf.f_anon, g_wf.f_domain,
                 g_wf.f_ca_mode[0] ? g_wf.f_ca_mode : "system", g_wf.f_ca_path,
                 g_wf.f_mac[0] ? g_wf.f_mac : "rand",
                 g_wf.f_band[0] ? g_wf.f_band : "auto",
                 g_wf.f_ip_mode[0] ? g_wf.f_ip_mode : "dhcp",
                 g_wf.f_ip4, g_wf.f_gw, g_wf.f_dns);
    }
    g_wf.connecting = true;
    g_wf.probe_fail_count = 0;
    g_wf.next_probe_ts = 0.0;
    snprintf(g_wf.target_ssid, sizeof(g_wf.target_ssid), "%.64s", g_wf.f_ssid);
    snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Connecting...");
    wf_spawn(1, 3, "connect", NULL, kv);
    explicit_bzero(kv, sizeof(kv));
    g_dirty = true;
}

static void wf_activate_net(int idx) {
    if (idx < 0 || idx >= g_wf.nnets) return;
    WfNet *n = &g_wf.nets[idx];
    g_wf.sel = idx;

    /* Clicking the active network opens Details instead of forcing a reconnect drop. */
    if (n->connected) {
        wf_load_details_for(n->ssid);
        wf_set_view(WF_VIEW_DETAILS, 1);
        return;
    }

    if (n->saved_id >= 0) {
        wf_prepare_saved_connect(n->ssid, n->sec, n->saved_id);
        wf_submit_connect();
        return;
    }

    snprintf(g_wf.f_ssid, sizeof(g_wf.f_ssid), "%s", n->ssid);
    snprintf(g_wf.f_sec, sizeof(g_wf.f_sec), "%s", n->sec);
    g_wf.f_saved_id = -1;
    g_wf.f_rssi = n->rssi;
    g_wf.f_hidden = false;
    g_wf.f_autoconnect = true;
    g_wf.f_psk[0] = 0;
    g_wf.f_pass[0] = 0;
    g_wf.f_ident[0] = 0;
    g_wf.f_anon[0] = 0;
    g_wf.f_domain[0] = 0;
    snprintf(g_wf.f_eap, sizeof(g_wf.f_eap), "PEAP");
    snprintf(g_wf.f_phase2, sizeof(g_wf.f_phase2), "MSCHAPV2");
    snprintf(g_wf.f_ca_mode, sizeof(g_wf.f_ca_mode), "system");
    g_wf.f_ca_path[0] = 0;
    snprintf(g_wf.f_mac, sizeof(g_wf.f_mac), "rand");
    snprintf(g_wf.f_band, sizeof(g_wf.f_band), "auto");
    snprintf(g_wf.f_ip_mode, sizeof(g_wf.f_ip_mode), "dhcp");
    g_wf.focus_field = 0;
    g_wf.show_pw = false;
    g_wf.adv_open = false;

    if (!strcasecmp(n->sec, "Open") || !strcasecmp(n->sec, "OWE")) {
        wf_submit_connect();
    } else if (!strcasecmp(n->sec, "802.1X")) {
        g_wf.prev_view = WF_VIEW_LIST;
        wf_set_view(WF_VIEW_ENTERPRISE, 1);
    } else {
        g_wf.prev_view = WF_VIEW_LIST;
        wf_set_view(WF_VIEW_PSK, 1);
    }
    g_dirty = true;
}

static void wf_detect_rfkill_local(void) {
    DIR *d = opendir("/sys/class/rfkill");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char tp[256], tv[32];
        snprintf(tp, sizeof(tp), "/sys/class/rfkill/%.64s/type", de->d_name);
        if (!read_small_file(tp, tv, sizeof(tv)) || strcmp(tv, "wlan") != 0)
            continue;
        char hp[256], sp[256], hv[16] = "", sv[16] = "";
        snprintf(hp, sizeof(hp), "/sys/class/rfkill/%.64s/hard", de->d_name);
        snprintf(sp, sizeof(sp), "/sys/class/rfkill/%.64s/soft", de->d_name);
        if (read_small_file(hp, hv, sizeof(hv)) && atoi(hv) != 0)
            snprintf(g_wf.rfkill, sizeof(g_wf.rfkill), "hard");
        else if (read_small_file(sp, sv, sizeof(sv)) && atoi(sv) != 0)
            snprintf(g_wf.rfkill, sizeof(g_wf.rfkill), "soft");
        else
            snprintf(g_wf.rfkill, sizeof(g_wf.rfkill), "unblocked");
        break;
    }
    closedir(d);
}

static void wf_toggle_radio(void) {
    if (!g_wf.rfkill[0]) wf_detect_rfkill_local();
    bool is_off = (!strcmp(g_wf.rfkill, "soft"));
    if (!strcmp(g_wf.rfkill, "hard")) {
        snprintf(g_wf.status_msg, sizeof(g_wf.status_msg), "Hardware Wi-Fi switch is off");
        g_dirty = true;
        return;
    }
    wf_spawn(1, 5, "radio", is_off ? "on" : "off", NULL);
}

static void wf_save_details(void) {
    char kv[1024];
    snprintf(kv, sizeof(kv),
             "ssid=%s\nid=%d\nautoconnect=%d\nhidden=%d\nband_pref=%s\nmac_mode=%s\nip_mode=%s\nip4=%s\ngw=%s\ndns=%s\n",
             g_wf.f_ssid, g_wf.f_saved_id,
             g_wf.f_autoconnect ? 1 : 0, g_wf.f_hidden ? 1 : 0,
             g_wf.f_band, g_wf.f_mac, g_wf.f_ip_mode,
             g_wf.f_ip4, g_wf.f_gw, g_wf.f_dns);
    wf_spawn(1, 5, "save-details", NULL, kv);
    wf_set_view(WF_VIEW_LIST, -1);
}

static void wf_forget_ssid(const char *ssid, int id) {
    char kv[160];
    snprintf(kv, sizeof(kv), "ssid=%s\nid=%d\n", ssid, id);
    wf_spawn(1, 5, "forget", NULL, kv);
    if (g_wf.view == WF_VIEW_DETAILS) wf_set_view(WF_VIEW_LIST, -1);
    g_dirty = true;
}

static void wf_copy_diag(void) {
    char txt[512];
    snprintf(txt, sizeof(txt),
             "SSID: %s\nBSSID: %s\nBand: %s Ch %d %s\nSignal: %d dBm\nSpeed: %d Mbps %s\nIPv4: %s\nGateway: %s\nDNS: %s\nMAC: %s (%s)\nStatus: %s\n",
             g_wf.ssid, g_wf.bssid, g_wf.band, g_wf.channel, g_wf.width,
             g_wf.rssi, g_wf.link_mbps, g_wf.wifi_gen,
             g_wf.ip4, g_wf.gw, g_wf.dns, g_wf.mac, g_wf.mac_mode,
             g_wf.portal == WF_PORTAL_ONLINE ? "online"
             : g_wf.portal == WF_PORTAL_REQUIRED ? "sign-in required"
             : g_wf.portal == WF_PORTAL_NO_INET ? "no internet" : "unknown");
    wf_copy_text(txt);
}

static void wf_append_utf8(char *dst, size_t cap, const char *utf8) {
    if (!utf8 || !utf8[0]) return;
    unsigned char c = (unsigned char)utf8[0];
    if (c < 0x20 || c == 0x7f) return;
    size_t dl = strlen(dst), ul = strlen(utf8);
    if (dl + ul + 1 < cap) memcpy(dst + dl, utf8, ul + 1);
}

static void wf_pop_utf8(char *dst) {
    size_t n = strlen(dst);
    if (n == 0) return;
    n--;
    while (n > 0 && ((unsigned char)dst[n] & 0xc0) == 0x80) n--;
    dst[n] = 0;
}

static char *wf_active_text_buf(size_t *out_cap) {
    if (g_wf.view == WF_VIEW_PSK) {
        *out_cap = sizeof(g_wf.f_psk);
        return g_wf.f_psk;
    }
    if (g_wf.view == WF_VIEW_ENTERPRISE) {
        switch (g_wf.focus_field) {
            case 0: *out_cap = sizeof(g_wf.f_ident); return g_wf.f_ident;
            case 1: *out_cap = sizeof(g_wf.f_pass); return g_wf.f_pass;
            case 2: *out_cap = sizeof(g_wf.f_domain); return g_wf.f_domain;
            case 3: *out_cap = sizeof(g_wf.f_anon); return g_wf.f_anon;
            case 4: *out_cap = sizeof(g_wf.f_ca_path); return g_wf.f_ca_path;
        }
    }
    if (g_wf.view == WF_VIEW_HIDDEN) {
        if (g_wf.focus_field == 0) { *out_cap = sizeof(g_wf.f_ssid); return g_wf.f_ssid; }
        if (!strcasecmp(g_wf.f_sec, "802.1X")) {
            if (g_wf.focus_field == 1) { *out_cap = sizeof(g_wf.f_ident); return g_wf.f_ident; }
            if (g_wf.focus_field == 2) { *out_cap = sizeof(g_wf.f_pass); return g_wf.f_pass; }
        } else if (strcasecmp(g_wf.f_sec, "Open") != 0) {
            if (g_wf.focus_field == 1) { *out_cap = sizeof(g_wf.f_psk); return g_wf.f_psk; }
        }
    }
    if (g_wf.view == WF_VIEW_DETAILS) {
        if (g_wf.err_focus && !strcmp(g_wf.last_err, "wrong_key")) {
            *out_cap = sizeof(g_wf.err_pw);
            return g_wf.err_pw;
        }
        if (g_wf.focus_field == 1) { *out_cap = sizeof(g_wf.f_ip4); return g_wf.f_ip4; }
        if (g_wf.focus_field == 2) { *out_cap = sizeof(g_wf.f_gw); return g_wf.f_gw; }
        if (g_wf.focus_field == 3) { *out_cap = sizeof(g_wf.f_dns); return g_wf.f_dns; }
    }
    *out_cap = 0;
    return NULL;
}

static void wf_handle_keysym(xkb_keysym_t sym, const char *utf8) {
    bool ctrl = g_xkb_state &&
        xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    bool shift = g_xkb_state &&
        xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
    g_wf.capslock = g_xkb_state &&
        xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0;

    if (sym == XKB_KEY_Escape) {
        if (g_wf.view != WF_VIEW_LIST) {
            wf_set_view(WF_VIEW_LIST, -1);
            g_wf.err_focus = false;
            return;
        }
        ln_switch_mode(4);
        return;
    }

    if (ctrl && (sym == XKB_KEY_s || sym == XKB_KEY_S)) {
        if (g_wf.view == WF_VIEW_DETAILS && g_wf.err_focus) g_wf.err_show_pw = !g_wf.err_show_pw;
        else g_wf.show_pw = !g_wf.show_pw;
        g_dirty = true;
        return;
    }
    if (ctrl && (sym == XKB_KEY_v || sym == XKB_KEY_V)) {
        size_t cap = 0;
        char *buf = wf_active_text_buf(&cap);
        if (buf && cap > 0) wf_paste_into(buf, cap);
        return;
    }

    if (g_wf.view == WF_VIEW_LIST) {
        if (sym == XKB_KEY_Up || sym == XKB_KEY_k) {
            if (g_wf.sel > 0) {
                g_wf.sel--;
                if (g_wf.sel < g_wf.scroll) g_wf.scroll = g_wf.sel;
                g_dirty = true;
            }
        } else if (sym == XKB_KEY_Down || sym == XKB_KEY_j) {
            if (g_wf.sel + 1 < g_wf.nnets) {
                g_wf.sel++;
                int vis = wf_portal_needed() ? 4 : 5;
                if (g_wf.sel >= g_wf.scroll + vis) g_wf.scroll = g_wf.sel - vis + 1;
                g_dirty = true;
            }
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            wf_activate_net(g_wf.sel);
        } else if (sym == XKB_KEY_r || sym == XKB_KEY_R) {
            g_wf.probe_fail_count = 0;
            g_wf.next_probe_ts = 0.0;
            if (wf_portal_needed()) wf_spawn(1, 4, "probe", NULL, NULL);
            else { g_wf.scanning = true; wf_spawn(1, 5, "scan", NULL, NULL); wf_refresh_all(); }
            g_dirty = true;
        } else if ((sym == XKB_KEY_o || sym == XKB_KEY_O) && wf_portal_needed()) {
            wf_open_portal_browser();
        } else if (sym == XKB_KEY_h || sym == XKB_KEY_H) {
            g_wf.f_ssid[0] = 0; g_wf.f_psk[0] = 0; g_wf.f_ident[0] = 0; g_wf.f_pass[0] = 0;
            snprintf(g_wf.f_sec, sizeof(g_wf.f_sec), "WPA2");
            g_wf.f_hidden = true; g_wf.f_saved_id = -1; g_wf.focus_field = 0;
            wf_set_view(WF_VIEW_HIDDEN, 1);
        } else if (sym == XKB_KEY_s || sym == XKB_KEY_S) {
            wf_set_view(WF_VIEW_SAVED, 1);
            g_wf.saved_sel = 0; g_wf.saved_scroll = 0;
        } else if (sym == XKB_KEY_d || sym == XKB_KEY_D) {
            wf_load_details_for(g_wf.ssid[0] ? g_wf.ssid : (g_wf.nnets > 0 ? g_wf.nets[g_wf.sel].ssid : ""));
            wf_set_view(WF_VIEW_DETAILS, 1);
        }
        return;
    }

    if (g_wf.view == WF_VIEW_SAVED) {
        if (sym == XKB_KEY_Up || sym == XKB_KEY_k) {
            if (g_wf.saved_sel > 0) {
                g_wf.saved_sel--;
                if (g_wf.saved_sel < g_wf.saved_scroll) g_wf.saved_scroll = g_wf.saved_sel;
                g_dirty = true;
            }
        } else if (sym == XKB_KEY_Down || sym == XKB_KEY_j) {
            if (g_wf.saved_sel + 1 < g_wf.nsaved) {
                g_wf.saved_sel++;
                if (g_wf.saved_sel >= g_wf.saved_scroll + 5) g_wf.saved_scroll = g_wf.saved_sel - 4;
                g_dirty = true;
            }
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (g_wf.saved_sel < g_wf.nsaved) {
                WfSaved *s = &g_wf.saved[g_wf.saved_sel];
                wf_prepare_saved_connect(s->ssid, s->sec, s->id);
                wf_submit_connect();
            }
        } else if (sym == XKB_KEY_f || sym == XKB_KEY_F || sym == XKB_KEY_Delete) {
            if (g_wf.saved_sel < g_wf.nsaved)
                wf_forget_ssid(g_wf.saved[g_wf.saved_sel].ssid, g_wf.saved[g_wf.saved_sel].id);
        } else if (sym == XKB_KEY_d || sym == XKB_KEY_D) {
            if (g_wf.saved_sel < g_wf.nsaved) {
                wf_load_details_for(g_wf.saved[g_wf.saved_sel].ssid);
                wf_set_view(WF_VIEW_DETAILS, 1);
            }
        }
        return;
    }

    if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
        if (g_wf.view == WF_VIEW_DETAILS) {
            /* Cycle only across currently rendered text inputs (avoid dead focus slots). */
            int slots[4], ns = 0;
            if (!strcmp(g_wf.last_err, "wrong_key")) slots[ns++] = 99;
            if (!strcmp(g_wf.f_ip_mode, "static")) {
                slots[ns++] = 1;
                slots[ns++] = 2;
            }
            slots[ns++] = 3;
            int cur_val = g_wf.err_focus ? 99 : g_wf.focus_field;
            int pos = -1;
            for (int i = 0; i < ns; i++) {
                if (slots[i] == cur_val) { pos = i; break; }
            }
            int next_pos = (pos < 0) ? 0 : ((pos + (shift ? ns - 1 : 1)) % ns);
            if (slots[next_pos] == 99) {
                g_wf.err_focus = true;
            } else {
                g_wf.err_focus = false;
                g_wf.focus_field = slots[next_pos];
            }
            g_dirty = true;
            return;
        }
        int nf = (g_wf.view == WF_VIEW_ENTERPRISE) ? (g_wf.adv_open ? 4 : 2)
               : (g_wf.view == WF_VIEW_HIDDEN)
                 ? (!strcasecmp(g_wf.f_sec, "802.1X") ? 3 : (!strcasecmp(g_wf.f_sec, "Open") ? 1 : 2))
               : 1;
        g_wf.err_focus = false;
        g_wf.focus_field = (g_wf.focus_field + (shift ? nf - 1 : 1)) % nf;
        g_dirty = true;
        return;
    }

    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (g_wf.view == WF_VIEW_PSK || g_wf.view == WF_VIEW_ENTERPRISE || g_wf.view == WF_VIEW_HIDDEN)
            wf_submit_connect();
        else if (g_wf.view == WF_VIEW_DETAILS) {
            if (g_wf.err_focus && !strcmp(g_wf.last_err, "wrong_key")) {
                wf_prepare_saved_connect(g_wf.err_ssid, g_wf.f_sec[0] ? g_wf.f_sec : "WPA2", -1);
                snprintf(g_wf.f_psk, sizeof(g_wf.f_psk), "%s", g_wf.err_pw);
                g_wf.f_autoconnect = true;
                wf_submit_connect();
            } else {
                wf_save_details();
            }
        }
        return;
    }

    size_t cap = 0;
    char *buf = wf_active_text_buf(&cap);
    if (!buf) return;
    if (sym == XKB_KEY_BackSpace) {
        wf_pop_utf8(buf);
        g_dirty = true;
    } else if (utf8 && utf8[0]) {
        wf_append_utf8(buf, cap, utf8);
        g_dirty = true;
    }
}

static void wf_stroke_card(cairo_t *cr, double x, double y, double w, double h, double a) {
    rounded_rect(cr, x, y, w, h, WF_R_CARD);
    set_color(cr, with_alpha(g_pal.fg, 0.12 * a));
    cairo_set_line_width(cr, WF_LINE_W);
    cairo_stroke(cr);
}

static void wf_draw_toggle_p(cairo_t *cr, double x, double y, double w, double h, double p, double a) {
    if (p < 0.0) p = 0.0;
    if (p > 1.0) p = 1.0;
    rounded_rect(cr, x, y, w, h, h * 0.5);
    Color bg = wf_mix(with_alpha(g_pal.fg, 0.08 * a), with_alpha(g_pal.color12, a), p);
    Color bd = wf_mix(with_alpha(g_pal.fg, 0.22 * a), with_alpha(g_pal.color12, 0.85 * a), p);
    set_color(cr, bg);
    cairo_fill_preserve(cr);
    set_color(cr, bd);
    cairo_set_line_width(cr, WF_LINE_W);
    cairo_stroke(cr);
    double r = h * 0.5 - 2.5;
    double cx = (x + r + 2.5) + ((x + w - r - 2.5) - (x + r + 2.5)) * p;
    cairo_arc(cr, cx, y + h * 0.5, r, 0, M_PI * 2.0);
    set_color(cr, wf_mix(with_alpha(g_pal.fg, 0.72 * a), with_alpha(g_pal.color0, a), p));
    cairo_fill(cr);
}

static void wf_draw_bars(cairo_t *cr, double x, double cy, int rssi, Color c_on, Color c_off) {
    int lvl = rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -77 ? 2 : 1;
    double hs[4] = { 4.0, 6.5, 9.5, 12.5 };
    for (int i = 0; i < 4; i++) {
        rounded_rect(cr, x + i * 3.4, cy + 6.2 - hs[i], 2.2, hs[i], 0.8);
        set_color(cr, i < lvl ? c_on : c_off);
        cairo_fill(cr);
    }
}

static void wf_draw_btn(cairo_t *cr, double x, double y, double w, double h,
                        const char *lbl, bool primary, double a, HitKind hk, int arg) {
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x, y, w, h, hk, arg };
    rounded_rect(cr, x, y, w, h, WF_R_INNER);
    if (primary) {
        set_color(cr, with_alpha(g_pal.color12, a));
        cairo_fill(cr);
    } else {
        set_color(cr, with_alpha(g_pal.fg, 0.12 * a));
        cairo_set_line_width(cr, WF_LINE_W);
        cairo_stroke(cr);
    }
    draw_ln_text_c(cr, lbl, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   8.4, x + w * 0.5, y + h * 0.5,
                   with_alpha(primary ? g_pal.color0 : g_pal.fg, a));
}

static void wf_mask_pw(const char *src, bool show, char *out, size_t cap) {
    if (show) {
        snprintf(out, cap, "%s", src);
        return;
    }
    size_t n = strlen(src);
    size_t o = 0;
    for (size_t i = 0; i < n && o + 4 < cap; i++) {
        out[o++] = (char)0xe2;
        out[o++] = (char)0x80;
        out[o++] = (char)0xa2;
    }
    out[o] = 0;
}

static void wf_draw_input(cairo_t *cr, double x, double y, double w, double h,
                          const char *val, const char *placeholder, bool focused,
                          bool secret, bool show_pw, double a, int field_id) {
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x, y, w - (secret ? 24.0 : 0.0), h, HIT_WF_FIELD, field_id };
    rounded_rect(cr, x, y, w, h, WF_R_INNER);
    set_color(cr, with_alpha(g_pal.fg, (focused ? 0.55 : 0.14) * a));
    cairo_set_line_width(cr, focused ? 1.1 : WF_LINE_W);
    cairo_stroke(cr);

    char disp[192];
    if (val[0]) {
        if (secret) wf_mask_pw(val, show_pw, disp, sizeof(disp));
        else snprintf(disp, sizeof(disp), "%.190s", val);
    } else {
        snprintf(disp, sizeof(disp), "%s", placeholder ? placeholder : "");
    }
    if (focused) {
        size_t dl = strlen(disp);
        if (dl + 2 < sizeof(disp)) { disp[dl] = '|'; disp[dl + 1] = 0; }
    }
    cairo_save(cr);
    cairo_rectangle(cr, x + 4.0, y, w - (secret ? 28.0 : 8.0), h);
    cairo_clip(cr);
    draw_ln_text_l(cr, disp, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.4, x + 8.0, y + h * 0.5,
                   with_alpha(g_pal.fg, (val[0] || focused ? 0.96 : 0.40) * a));
    cairo_restore(cr);
    if (secret) {
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ x + w - 24.0, y, 24.0, h, HIT_WF_EYE, field_id };
        draw_ln_text_c(cr, show_pw ? "\uf070" : "\uf06e", g_cfg.font_main,
                       PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.6, x + w - 12.0, y + h * 0.5, with_alpha(g_pal.fg, 0.62 * a));
    }
}

static void wf_draw_list_view(cairo_t *cr, double lx, double lw, double rx, double rw,
                              double col_top, double col_bot, bool portal, double a) {
    double avail = col_bot - col_top;
    double gap = 10.0;
    bool conn = (!strcmp(g_wf.state, "COMPLETED") && g_wf.ssid[0]);

    /* Left column fills exact [col_top, col_bot] flush with right column. */
    double qa_h = portal ? 82.0 : 92.0;
    double top_h = avail - qa_h - gap;
    if (top_h < 108.0) { top_h = 108.0; qa_h = avail - top_h - gap; }
    double qa_y = col_top + top_h + gap;

    wf_stroke_card(cr, lx, col_top, lw, top_h, a);
    double pad = portal ? 10.0 : 12.0;
    const char *st_lbl = g_wf.connecting ? "CONNECTING"
                       : g_wf.doas_err ? "SETUP REQUIRED"
                       : !strcmp(g_wf.rfkill, "soft") || !strcmp(g_wf.rfkill, "hard") ? "WIFI OFF"
                       : portal ? "SIGN-IN REQUIRED"
                       : (conn ? "CONNECTED" : "DISCONNECTED");

    double dot_a = (conn || portal) ? 1.0 : (g_wf.connecting ? (0.45 + 0.55 * (0.5 + 0.5 * sin(anim_now_sec() * 6.0))) : 0.35);
    cairo_arc(cr, lx + pad + 3.0, col_top + pad + 5.0, 3.0, 0, M_PI * 2.0);
    set_color(cr, with_alpha((conn || portal || g_wf.connecting) ? g_pal.color12 : g_pal.fg, dot_a * a));
    cairo_fill(cr);
    draw_ln_text_l(cr, st_lbl, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.6, lx + pad + 11.0, col_top + pad + 5.0,
                   with_alpha(g_pal.fg, 0.72 * a));
    if (conn && g_wf.band[0])
        draw_ln_text_r(cr, g_wf.band, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.6, lx + lw - pad, col_top + pad + 5.0, with_alpha(g_pal.fg, 0.72 * a));

    const char *show_ssid = g_wf.connecting && g_wf.target_ssid[0] ? g_wf.target_ssid
                          : (conn ? g_wf.ssid : (g_wf.doas_err ? "fioren-wifictl" : "No network"));
    char title[48];
    truncate_utf8_cp(show_ssid, title, sizeof(title), 18, 16);
    draw_ln_text_l(cr, title, g_cfg.font_serif, PANGO_WEIGHT_BOLD, PANGO_STYLE_ITALIC,
                   portal ? 14.2 : 16.5, lx + pad, col_top + pad + (portal ? 21.0 : 26.0), with_alpha(g_pal.fg, a));

    char sub[80];
    if (g_wf.doas_err) {
        snprintf(sub, sizeof(sub), "Install binary & doas rule");
    } else if (conn) {
        snprintf(sub, sizeof(sub), "%s  \u00b7  %d dBm  \u00b7  Ch %d",
                 g_wf.security[0] ? g_wf.security : "WPA2", g_wf.rssi, g_wf.channel);
    } else if (g_wf.status_msg[0]) {
        snprintf(sub, sizeof(sub), "%.79s", g_wf.status_msg);
    } else {
        snprintf(sub, sizeof(sub), "Select a network on the right");
    }
    draw_ln_text_l(cr, sub, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   7.5, lx + pad, col_top + pad + (portal ? 37.0 : 44.0), with_alpha(g_pal.fg, 0.56 * a));

    double div_y = col_top + pad + (portal ? 46.0 : 56.0);
    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, lx + pad, div_y, lw - pad * 2.0, WF_LINE_W);
    cairo_fill(cr);

    double ry_meta = div_y + (portal ? 12.0 : 14.0);
    double step_y = portal ? 14.0 : 17.0;
    if (conn) {
        draw_ln_text_l(cr, "IPv4", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.6, lx + pad, ry_meta, with_alpha(g_pal.fg, 0.52 * a));
        draw_ln_text_r(cr, g_wf.ip4[0] ? g_wf.ip4 : "--", g_cfg.font_main, PANGO_WEIGHT_MEDIUM,
                       PANGO_STYLE_NORMAL, 7.8, lx + lw - pad, ry_meta, with_alpha(g_pal.fg, 0.90 * a));
        if (portal) {
            draw_ln_text_l(cr, "Gateway", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                           7.6, lx + pad, ry_meta + step_y, with_alpha(g_pal.fg, 0.52 * a));
            draw_ln_text_r(cr, g_wf.gw[0] ? g_wf.gw : "--", g_cfg.font_main, PANGO_WEIGHT_MEDIUM,
                           PANGO_STYLE_NORMAL, 7.8, lx + lw - pad, ry_meta + step_y, with_alpha(g_pal.fg, 0.90 * a));
        } else {
            char sp[40];
            if (g_wf.link_mbps > 0 && g_wf.wifi_gen[0])
                snprintf(sp, sizeof(sp), "%d Mbps \u00b7 %s", g_wf.link_mbps, g_wf.wifi_gen);
            else if (g_wf.link_mbps > 0) snprintf(sp, sizeof(sp), "%d Mbps", g_wf.link_mbps);
            else snprintf(sp, sizeof(sp), "--");
            draw_ln_text_l(cr, "Link Speed", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                           7.6, lx + pad, ry_meta + step_y, with_alpha(g_pal.fg, 0.52 * a));
            draw_ln_text_r(cr, sp, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                           7.8, lx + lw - pad, ry_meta + step_y, with_alpha(g_pal.fg, 0.90 * a));
            draw_ln_text_l(cr, "MAC Mode", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                           7.6, lx + pad, ry_meta + step_y * 2.0, with_alpha(g_pal.fg, 0.52 * a));
            draw_ln_text_r(cr, !strcmp(g_wf.mac_mode, "perm") ? "Hardware" : "Per-network",
                           g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                           7.8, lx + lw - pad, ry_meta + step_y * 2.0, with_alpha(g_pal.fg, 0.90 * a));
        }
    }

    double bh = 26.0, by = col_top + top_h - pad - bh;
    double bw = (lw - pad * 2.0 - 7.0) * 0.5;
    if (conn) {
        if (portal)
            wf_draw_btn(cr, lx + pad, by, bw, bh, "\uf0c5 Copy URL", false, a, HIT_WF_ACT, 10);
        else
            wf_draw_btn(cr, lx + pad, by, bw, bh, "\uf013 Details", false, a, HIT_WF_ACT, 1);
        wf_draw_btn(cr, lx + pad + bw + 7.0, by, bw, bh, "\uf00d Disconnect", false, a, HIT_WF_ACT, 2);
    } else if (!strcmp(g_wf.rfkill, "soft")) {
        wf_draw_btn(cr, lx + pad, by, lw - pad * 2.0, bh, "Turn On Wi-Fi", true, a, HIT_WF_RADIO, 0);
    }

    /* Quick Actions card anchored flush to col_bot. */
    wf_stroke_card(cr, lx, qa_y, lw, qa_h, a);
    draw_ln_text_l(cr, "QUICK ACTIONS", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.2, lx + pad, qa_y + 13.0, with_alpha(g_pal.fg, 0.48 * a));
    double qr_top = qa_y + 24.0;
    double qr_h = (qa_h - 28.0) / 3.0;
    const char *q_ico[3] = { "\uf067", "\uf02e", "\U000f0318" };
    const char *q_lbl[3] = { "Join hidden network...", "Saved networks",
                             g_wf.eth_up ? "Ethernet (connected)" : "Ethernet (unplugged)" };
    for (int i = 0; i < 3; i++) {
        double ry = qr_top + i * qr_h;
        if (i < 2 && g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ lx + 4.0, ry, lw - 8.0, qr_h, HIT_WF_ACT, 3 + i };
        double cy = ry + qr_h * 0.5;
        double qhl = (i < 2) ? g_wf.qa_hl[i] : 0.0;
        Color tc = with_alpha(g_pal.fg, (i == 2 && !g_wf.eth_up ? 0.38 : (0.78 + 0.22 * qhl)) * a);
        draw_ln_text_c(cr, q_ico[i], g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.2, lx + pad + 6.0, cy, tc);
        draw_ln_text_l(cr, q_lbl[i], g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.9, lx + pad + 18.0, cy, tc);
        if (i == 1) {
            char cnt[16];
            snprintf(cnt, sizeof(cnt), "%d", g_wf.nsaved);
            draw_ln_text_r(cr, cnt, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                           7.6, lx + lw - pad - 11.0, cy, with_alpha(g_pal.fg, 0.50 * a));
        }
        if (i < 2)
            draw_ln_text_r(cr, "\uf054", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                           6.8, lx + lw - pad, cy, with_alpha(g_pal.fg, 0.45 * a));
        else
            draw_ln_text_r(cr, g_wf.eth_up ? g_wf.eth_ip : "off", g_cfg.font_main, PANGO_WEIGHT_NORMAL,
                           PANGO_STYLE_NORMAL, 7.4, lx + lw - pad, cy, with_alpha(g_pal.fg, 0.38 * a));
    }

    /* Right column: AVAILABLE NETWORKS filling exact [col_top, col_bot]. */
    draw_ln_text_l(cr, "AVAILABLE NETWORKS", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.2, rx + 2.0, col_top + 5.0, with_alpha(g_pal.fg, 0.48 * a));

    double list_y = col_top + 16.0;
    double list_h = col_bot - list_y;
    int vis = portal ? 4 : 5;
    double row_gap = 6.0;
    double row_h = (list_h - row_gap * (vis - 1)) / (double)vis;
    if (row_h > 50.0) row_h = 50.0;
    if (row_h < 34.0) row_h = 34.0;

    if (g_wf.nnets == 0) {
        wf_stroke_card(cr, rx, list_y, rw, list_h, a);
        const char *msg = g_wf.doas_err ? "fioren-wifictl not configured"
                        : !strcmp(g_wf.rfkill, "soft") ? "Wi-Fi is turned off"
                        : g_wf.scanning ? "Scanning..."
                        : "No networks found";
        draw_ln_text_c(cr, msg, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.6, rx + rw * 0.5, list_y + list_h * 0.5, with_alpha(g_pal.fg, 0.50 * a));
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, rx - 1.0, list_y - 1.0, rw + 2.0, list_h + 2.0);
    cairo_clip(cr);

    double step = row_h + row_gap;
    for (int i = 0; i < g_wf.nnets; i++) {
        double ry = list_y + ((double)i - g_wf.scroll_y) * step;
        if (ry + row_h < list_y - 2.0 || ry > list_y + list_h + 2.0) continue;
        WfNet *n = &g_wf.nets[i];
        double cp = g_wf.row_conn[i];
        double hp = g_wf.row_hl[i];
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ rx, ry, rw, row_h, HIT_WF_ROW, i };

        /* Primary fill ONLY when connected; unconnected rows use subtle outline highlight. */
        rounded_rect(cr, rx, ry, rw, row_h, WF_R_CARD);
        if (cp > 0.005) {
            set_color(cr, with_alpha(g_pal.color12, cp * a));
            cairo_fill_preserve(cr);
        }
        double bd_a = (0.12 + 0.32 * hp) * (1.0 - cp * 0.8) * a;
        set_color(cr, with_alpha(g_pal.fg, bd_a));
        cairo_set_line_width(cr, WF_LINE_W + 0.25 * hp);
        cairo_stroke(cr);

        Color tc = wf_mix(with_alpha(g_pal.fg, (0.88 + 0.12 * hp) * a), with_alpha(g_pal.color0, a), cp);
        Color sc = wf_mix(with_alpha(g_pal.fg, (0.50 + 0.14 * hp) * a), with_alpha(g_pal.color0, 0.78 * a), cp);
        Color boff = wf_mix(with_alpha(g_pal.fg, 0.18 * a), with_alpha(g_pal.color0, 0.25 * a), cp);
        wf_draw_bars(cr, rx + 12.0, ry + row_h * 0.5, n->rssi, tc, boff);

        char sn[48];
        truncate_utf8_cp(n->ssid, sn, sizeof(sn), 26, 24);
        draw_ln_text_l(cr, sn, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       9.0, rx + 32.0, ry + row_h * 0.5 - 6.5, tc);

        bool is_open = !strcasecmp(n->sec, "Open");
        bool is_eap = !strcasecmp(n->sec, "802.1X");
        const char *lic = is_open ? "\uf09c" : (is_eap ? "\uf3ed" : "\uf023");
        draw_ln_text_l(cr, lic, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.4, rx + 32.0, ry + row_h * 0.5 + 7.5, sc);
        char meta[48];
        if (is_open) snprintf(meta, sizeof(meta), "%s \u00b7 Unencrypted", n->bands);
        else if (is_eap) snprintf(meta, sizeof(meta), "%s \u00b7 802.1X", n->bands);
        else snprintf(meta, sizeof(meta), "%s", n->bands);
        draw_ln_text_l(cr, meta, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.5, rx + 44.0, ry + row_h * 0.5 + 7.5, sc);

        const char *bdg = (g_wf.connecting && !strcmp(n->ssid, g_wf.target_ssid)) ? "..."
                        : (!strcasecmp(n->ssid, "eduroam") ? "eduroam" : n->sec);
        int bw_px = 0;
        PangoLayout *bl = make_layout(cr, bdg, g_cfg.font_main, PANGO_WEIGHT_BOLD, 7.2, &bw_px, NULL);
        g_object_unref(bl);
        double bx = rx + rw - 24.0 - (bw_px + 10.0);
        rounded_rect(cr, bx, ry + row_h * 0.5 - 8.5, bw_px + 10.0, 17.0, WF_R_BADGE);
        set_color(cr, wf_mix(with_alpha(g_pal.fg, (0.18 + 0.16 * hp) * a), with_alpha(g_pal.color0, 0.45 * a), cp));
        cairo_set_line_width(cr, WF_LINE_W);
        cairo_stroke(cr);
        draw_ln_text_c(cr, bdg, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.2, bx + (bw_px + 10.0) * 0.5, ry + row_h * 0.5, tc);
        draw_ln_text_r(cr, "\uf054", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.0, rx + rw - 11.0, ry + row_h * 0.5, sc);
    }
    cairo_restore(cr);
}

static void wf_draw_form_view(cairo_t *cr, double lx, double lw, double rx, double rw,
                              double col_top, double col_bot, double a) {
    double ch = col_bot - col_top;
    double pad = 12.0;

    /* Left summary card spans full [col_top, col_bot]. */
    wf_stroke_card(cr, lx, col_top, lw, ch, a);
    bool is_ent = (g_wf.view == WF_VIEW_ENTERPRISE);
    bool is_hid = (g_wf.view == WF_VIEW_HIDDEN);
    draw_ln_text_l(cr, is_ent ? "\uf19d 802.1X" : (is_hid ? "\uf070 HIDDEN" : "\uf023 SECURITY"),
                   g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.6, lx + pad, col_top + pad + 6.0, with_alpha(g_pal.fg, 0.72 * a));
    draw_ln_text_l(cr, is_hid ? "Hidden network" : g_wf.f_ssid,
                   g_cfg.font_serif, PANGO_WEIGHT_BOLD, PANGO_STYLE_ITALIC,
                   16.5, lx + pad, col_top + pad + 28.0, with_alpha(g_pal.fg, a));
    char meta[64];
    if (is_ent) snprintf(meta, sizeof(meta), "WPA2/3-Enterprise \u00b7 %d dBm", g_wf.f_rssi);
    else if (is_hid) snprintf(meta, sizeof(meta), "scan_ssid=1");
    else snprintf(meta, sizeof(meta), "%s \u00b7 %d dBm", g_wf.f_sec, g_wf.f_rssi);
    draw_ln_text_l(cr, meta, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   7.6, lx + pad, col_top + pad + 48.0, with_alpha(g_pal.fg, 0.56 * a));

    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, lx + pad, col_top + pad + 60.0, lw - pad * 2.0, WF_LINE_W);
    cairo_fill(cr);

    if (is_ent) {
        char ebuf[64];
        snprintf(ebuf, sizeof(ebuf), "%s \u00b7 %s \u00b7 NT-hash",
                 g_wf.f_eap, g_wf.f_phase2);
        draw_ln_text_l(cr, ebuf, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.6, lx + pad, col_top + pad + 76.0, with_alpha(g_pal.fg, 0.72 * a));
    }
    if (g_wf.capslock)
        draw_ln_text_l(cr, "Caps Lock is ON", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.6, lx + pad, col_bot - pad - 6.0, with_alpha(g_pal.fg, 0.80 * a));
    else if (is_ent && !strcasecmp(g_wf.f_ssid, "eduroam") && g_wf.f_ident[0] && !strchr(g_wf.f_ident, '@'))
        draw_ln_text_l(cr, "Use nim@campus.ac.id", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.6, lx + pad, col_bot - pad - 6.0, with_alpha(g_pal.fg, 0.65 * a));

    /* Right form card spans full [col_top, col_bot]. */
    wf_stroke_card(cr, rx, col_top, rw, ch, a);
    double fy = col_top + pad;
    double fw = rw - pad * 2.0;

    if (g_wf.view == WF_VIEW_PSK) {
        draw_ln_text_l(cr, "PASSWORD", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.2, rx + pad, fy + 6.0, with_alpha(g_pal.fg, 0.56 * a));
        wf_draw_input(cr, rx + pad, fy + 16.0, fw, 28.0, g_wf.f_psk, "Enter password",
                      true, true, g_wf.show_pw, a, 0);
    } else if (is_hid) {
        draw_ln_text_l(cr, "NETWORK NAME (SSID)", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.2, rx + pad, fy + 6.0, with_alpha(g_pal.fg, 0.56 * a));
        wf_draw_input(cr, rx + pad, fy + 16.0, fw, 26.0, g_wf.f_ssid, "SSID",
                      g_wf.focus_field == 0, false, false, a, 0);
        fy += 48.0;
        draw_ln_text_l(cr, "SECURITY", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.2, rx + pad, fy + 6.0, with_alpha(g_pal.fg, 0.56 * a));
        const char *secs[3] = { "WPA2", "Open", "802.1X" };
        double sw = (fw - 10.0) / 3.0;
        for (int i = 0; i < 3; i++)
            wf_draw_btn(cr, rx + pad + i * (sw + 5.0), fy + 15.0, sw, 22.0, secs[i],
                        !strcasecmp(g_wf.f_sec, secs[i]), a, HIT_WF_OPT, 10 + i);
        fy += 46.0;
        if (!strcasecmp(g_wf.f_sec, "802.1X")) {
            draw_ln_text_l(cr, "IDENTITY / NIM", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                           7.2, rx + pad, fy + 6.0, with_alpha(g_pal.fg, 0.56 * a));
            wf_draw_input(cr, rx + pad, fy + 15.0, fw, 24.0, g_wf.f_ident, "username or nim@campus.ac.id",
                          g_wf.focus_field == 1, false, false, a, 1);
            fy += 46.0;
            draw_ln_text_l(cr, "PASSWORD", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                           7.2, rx + pad, fy + 6.0, with_alpha(g_pal.fg, 0.56 * a));
            wf_draw_input(cr, rx + pad, fy + 15.0, fw, 24.0, g_wf.f_pass, "Password",
                          g_wf.focus_field == 2, true, g_wf.show_pw, a, 2);
        } else if (strcasecmp(g_wf.f_sec, "Open") != 0) {
            draw_ln_text_l(cr, "PASSWORD", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                           7.2, rx + pad, fy + 6.0, with_alpha(g_pal.fg, 0.56 * a));
            wf_draw_input(cr, rx + pad, fy + 15.0, fw, 26.0, g_wf.f_psk, "Password",
                          g_wf.focus_field == 1, true, g_wf.show_pw, a, 1);
        }
    } else {
        draw_ln_text_l(cr, "IDENTITY / NIM / EMAIL", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.2, rx + pad, fy + 5.0, with_alpha(g_pal.fg, 0.56 * a));
        wf_draw_input(cr, rx + pad, fy + 14.0, fw, 25.0, g_wf.f_ident,
                      !strcasecmp(g_wf.f_ssid, "eduroam") ? "nim@campus.ac.id" : "NIM / Username",
                      g_wf.focus_field == 0, false, false, a, 0);
        fy += 44.0;
        draw_ln_text_l(cr, "PASSWORD", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.2, rx + pad, fy + 5.0, with_alpha(g_pal.fg, 0.56 * a));
        wf_draw_input(cr, rx + pad, fy + 14.0, fw, 25.0, g_wf.f_pass, "Password",
                      g_wf.focus_field == 1, true, g_wf.show_pw, a, 1);
        fy += 44.0;

        draw_ln_text_l(cr, "EAP METHOD", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.2, rx + pad, fy + 5.0, with_alpha(g_pal.fg, 0.56 * a));
        double ew = (fw - 6.0) * 0.5;
        wf_draw_btn(cr, rx + pad, fy + 14.0, ew, 21.0, "PEAP", !strcasecmp(g_wf.f_eap, "PEAP"), a, HIT_WF_OPT, 0);
        wf_draw_btn(cr, rx + pad + ew + 6.0, fy + 14.0, ew, 21.0, "TTLS", !strcasecmp(g_wf.f_eap, "TTLS"), a, HIT_WF_OPT, 1);
        fy += 40.0;

        draw_ln_text_l(cr, "INNER AUTH", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       7.2, rx + pad, fy + 5.0, with_alpha(g_pal.fg, 0.56 * a));
        const char *phs[3] = { "MSCHAPv2", "PAP", "GTC" };
        double pw = (fw - 10.0) / 3.0;
        for (int i = 0; i < 3; i++)
            wf_draw_btn(cr, rx + pad + i * (pw + 5.0), fy + 14.0, pw, 21.0, phs[i],
                        !strcasecmp(g_wf.f_phase2, phs[i]), a, HIT_WF_OPT, 2 + i);
        fy += 41.0;

        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ rx + pad, fy, fw, 18.0, HIT_WF_ADV, 0 };
        draw_ln_text_l(cr, g_wf.adv_open ? "\uf078 Advanced" : "\uf054 Advanced",
                       g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.4, rx + pad, fy + 9.0, with_alpha(g_pal.fg, 0.65 * a));
        draw_ln_text_r(cr, !strcmp(g_wf.f_ca_mode, "trust_any") ? "No CA check"
                       : (!strcmp(g_wf.f_ca_mode, "file") ? "Custom CA" : "System CA"),
                       g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.2, rx + rw - pad, fy + 9.0, with_alpha(g_pal.fg, 0.48 * a));
        if (g_wf.adv_p > 0.02) {
            double aa = a * g_wf.adv_p;
            fy += 20.0 * g_wf.adv_p;
            wf_draw_input(cr, rx + pad, fy, fw * 0.48, 22.0, g_wf.f_domain, "domain_suffix_match",
                          g_wf.focus_field == 2, false, false, aa, 2);
            wf_draw_input(cr, rx + pad + fw * 0.52, fy, fw * 0.48, 22.0, g_wf.f_anon, "anonymous@domain",
                          g_wf.focus_field == 3, false, false, aa, 3);
        }
    }

    double bh = 26.0, by = col_bot - pad - bh;
    wf_draw_btn(cr, rx + pad, by, 78.0, bh, "Cancel", false, a, HIT_WF_BACK, 0);
    wf_draw_btn(cr, rx + rw - pad - 108.0, by, 108.0, bh, "\uf023 Connect", true, a, HIT_WF_ACT, 6);
}

static void wf_draw_saved_view(cairo_t *cr, double x, double w, double col_top, double col_bot, double a) {
    draw_ln_text_l(cr, "SAVED NETWORKS", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.2, x + 2.0, col_top + 5.0, with_alpha(g_pal.fg, 0.48 * a));
    double list_y = col_top + 16.0, list_h = col_bot - list_y;
    if (g_wf.nsaved == 0) {
        wf_stroke_card(cr, x, list_y, w, list_h, a);
        draw_ln_text_c(cr, "No saved networks", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.6, x + w * 0.5, list_y + list_h * 0.5, with_alpha(g_pal.fg, 0.50 * a));
        return;
    }
    int vis = 5;
    double gap = 6.0;
    double rh = (list_h - gap * (vis - 1)) / (double)vis;
    for (int i = 0; i < vis; i++) {
        int idx = g_wf.saved_scroll + i;
        if (idx >= g_wf.nsaved) break;
        WfSaved *s = &g_wf.saved[idx];
        double ry = list_y + i * (rh + gap);
        double cp = g_wf.saved_conn[idx];
        double hp = g_wf.saved_hl[idx];
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ x, ry, w - 130.0, rh, HIT_WF_SAVED_ROW, idx };
        rounded_rect(cr, x, ry, w, rh, WF_R_CARD);
        if (cp > 0.005) {
            set_color(cr, with_alpha(g_pal.color12, cp * a));
            cairo_fill_preserve(cr);
        }
        set_color(cr, with_alpha(g_pal.fg, (0.12 + 0.32 * hp) * (1.0 - cp * 0.8) * a));
        cairo_set_line_width(cr, WF_LINE_W + 0.25 * hp);
        cairo_stroke(cr);
        Color tc = wf_mix(with_alpha(g_pal.fg, (0.88 + 0.12 * hp) * a), with_alpha(g_pal.color0, a), cp);
        Color sc = wf_mix(with_alpha(g_pal.fg, 0.52 * a), with_alpha(g_pal.color0, 0.78 * a), cp);
        draw_ln_text_l(cr, s->ssid, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       9.0, x + 12.0, ry + rh * 0.5 - 6.0, tc);
        char sub[64];
        snprintf(sub, sizeof(sub), "%s \u00b7 %s \u00b7 %s",
                 s->sec, s->autoconnect ? "Auto" : "Manual",
                 !strcmp(s->mac_mode, "perm") ? "HW MAC" : "Random MAC");
        draw_ln_text_l(cr, sub, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.4, x + 12.0, ry + rh * 0.5 + 7.5, sc);
        wf_draw_btn(cr, x + w - 122.0, ry + rh * 0.5 - 11.0, 56.0, 22.0, "Details", false, a, HIT_WF_ACT, 100 + idx);
        wf_draw_btn(cr, x + w - 60.0, ry + rh * 0.5 - 11.0, 52.0, 22.0, "Forget", false, a, HIT_WF_ACT, 200 + idx);
    }
}

static void wf_draw_details_view(cairo_t *cr, double lx, double lw, double rx, double rw,
                                 double col_top, double col_bot, double a) {
    double pad = 12.0;

    /* Left column: minimal 1-line error recovery cards filling [col_top, col_bot]. */
    draw_ln_text_l(cr, "STATUS", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.2, lx + 2.0, col_top + 5.0, with_alpha(g_pal.fg, 0.48 * a));
    double ey = col_top + 16.0, eh = col_bot - ey;
    bool has_err = (g_wf.last_err[0] && strcmp(g_wf.last_err, "none") != 0) ||
                   (g_wf.portal == WF_PORTAL_NO_INET);

    if (has_err) {
        wf_stroke_card(cr, lx, ey, lw, eh, a);
        const char *etitle = !strcmp(g_wf.last_err, "wrong_key") ? "Wrong password"
                           : !strcmp(g_wf.last_err, "cert_err") ? "Untrusted cert"
                           : !strcmp(g_wf.last_err, "eap_fail") ? "Auth failed"
                           : !strcmp(g_wf.last_err, "assoc_reject") ? "Rejected by AP"
                           : !strcmp(g_wf.last_err, "not_found") ? "Not in range"
                           : !strcmp(g_wf.last_err, "dhcp_timeout") ? "DHCP timeout"
                           : !strcmp(g_wf.last_err, "timeout") ? "Timed out"
                           : !strcmp(g_wf.last_err, "wpa_err") ? "Wi-Fi daemon error"
                           : !strcmp(g_wf.last_err, "select_failed") ? "Select failed"
                           : !strcmp(g_wf.last_err, "connect_err") ? "Connection failed"
                           : "No internet";
        draw_ln_text_l(cr, g_wf.err_ssid[0] ? g_wf.err_ssid : g_wf.ssid,
                       g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       9.0, lx + pad, ey + pad + 6.0, with_alpha(g_pal.fg, a));
        draw_ln_text_r(cr, etitle, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.6, lx + lw - pad, ey + pad + 6.0, with_alpha(g_pal.fg, 0.65 * a));
        if (!strcmp(g_wf.last_err, "wrong_key")) {
            wf_draw_input(cr, lx + pad, ey + pad + 24.0, lw - pad * 2.0 - 66.0, 26.0,
                          g_wf.err_pw, "Password", g_wf.err_focus, true, g_wf.err_show_pw, a, 99);
            wf_draw_btn(cr, lx + lw - pad - 60.0, ey + pad + 24.0, 60.0, 26.0, "Retry",
                        true, a, HIT_WF_ERR_ACT, 0);
        } else if (!strcmp(g_wf.last_err, "cert_err")) {
            if (g_wf.last_err_detail[0])
                draw_ln_text_l(cr, g_wf.last_err_detail, g_cfg.font_main, PANGO_WEIGHT_NORMAL,
                               PANGO_STYLE_NORMAL, 7.6, lx + pad, ey + pad + 26.0, with_alpha(g_pal.fg, 0.60 * a));
            double bw = (lw - pad * 2.0 - 7.0) * 0.5;
            wf_draw_btn(cr, lx + pad, ey + pad + 44.0, bw, 25.0, "Trust & Retry", true, a, HIT_WF_ERR_ACT, 1);
            wf_draw_btn(cr, lx + pad + bw + 7.0, ey + pad + 44.0, bw, 25.0, "Cancel", false, a, HIT_WF_ERR_ACT, 2);
        } else {
            double bw = (lw - pad * 2.0 - 7.0) * 0.5;
            wf_draw_btn(cr, lx + pad, ey + pad + 30.0, bw, 25.0, "Renew DHCP", false, a, HIT_WF_ERR_ACT, 3);
            wf_draw_btn(cr, lx + pad + bw + 7.0, ey + pad + 30.0, bw, 25.0, "DNS 1.1.1.1", false, a, HIT_WF_ERR_ACT, 4);
        }
    } else {
        wf_stroke_card(cr, lx, ey, lw, eh, a);
        draw_ln_text_l(cr, g_wf.ssid[0] ? g_wf.ssid : "Disconnected",
                       g_cfg.font_serif, PANGO_WEIGHT_BOLD, PANGO_STYLE_ITALIC,
                       15.5, lx + pad, ey + pad + 18.0, with_alpha(g_pal.fg, a));
        char dbuf[64];
        snprintf(dbuf, sizeof(dbuf), "BSSID  %s", g_wf.bssid[0] ? g_wf.bssid : "--");
        draw_ln_text_l(cr, dbuf, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.4, lx + pad, ey + pad + 42.0, with_alpha(g_pal.fg, 0.62 * a));
        snprintf(dbuf, sizeof(dbuf), "MAC    %s", g_wf.mac[0] ? g_wf.mac : "--");
        draw_ln_text_l(cr, dbuf, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.4, lx + pad, ey + pad + 58.0, with_alpha(g_pal.fg, 0.62 * a));
        snprintf(dbuf, sizeof(dbuf), "GW     %s", g_wf.gw[0] ? g_wf.gw : "--");
        draw_ln_text_l(cr, dbuf, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.4, lx + pad, ey + pad + 74.0, with_alpha(g_pal.fg, 0.62 * a));
        wf_draw_btn(cr, lx + pad, col_bot - pad - 26.0, lw - pad * 2.0, 26.0,
                    "Renew DHCP", false, a, HIT_WF_ERR_ACT, 3);
    }

    /* Right column: DETAILS card spanning exact [col_top, col_bot]. */
    draw_ln_text_l(cr, "DETAILS", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.2, rx + 2.0, col_top + 5.0, with_alpha(g_pal.fg, 0.48 * a));
    wf_stroke_card(cr, rx, ey, rw, eh, a);

    draw_ln_text_l(cr, g_wf.f_ssid, g_cfg.font_serif, PANGO_WEIGHT_BOLD, PANGO_STYLE_ITALIC,
                   14.5, rx + pad, ey + pad + 8.0, with_alpha(g_pal.fg, a));
    double ry = ey + pad + 30.0, row_s = 28.0;

    draw_ln_text_l(cr, "Auto-connect", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.0, rx + pad, ry, with_alpha(g_pal.fg, 0.78 * a));
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ rx + rw - pad - 36.0, ry - 10.0, 36.0, 20.0, HIT_WF_TOGGLE, 0 };
    wf_draw_toggle_p(cr, rx + rw - pad - 32.0, ry - 8.5, 32.0, 17.0, g_wf.auto_p, a);
    ry += row_s;

    draw_ln_text_l(cr, "Hidden SSID", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.0, rx + pad, ry, with_alpha(g_pal.fg, 0.78 * a));
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ rx + rw - pad - 36.0, ry - 10.0, 36.0, 20.0, HIT_WF_TOGGLE, 1 };
    wf_draw_toggle_p(cr, rx + rw - pad - 32.0, ry - 8.5, 32.0, 17.0, g_wf.hidden_p, a);
    ry += row_s;

    draw_ln_text_l(cr, "Band", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.0, rx + pad, ry, with_alpha(g_pal.fg, 0.78 * a));
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ rx + rw - pad - 90.0, ry - 10.0, 90.0, 20.0, HIT_WF_TOGGLE, 2 };
    draw_ln_text_r(cr, !strcmp(g_wf.f_band, "5g") ? "5G pref"
                   : !strcmp(g_wf.f_band, "2g") ? "2.4G pref"
                   : !strcmp(g_wf.f_band, "6g") ? "6G pref" : "Auto",
                   g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.0, rx + rw - pad, ry, with_alpha(g_pal.fg, 0.90 * a));
    ry += row_s;

    draw_ln_text_l(cr, "MAC", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.0, rx + pad, ry, with_alpha(g_pal.fg, 0.78 * a));
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ rx + rw - pad - 100.0, ry - 10.0, 100.0, 20.0, HIT_WF_TOGGLE, 3 };
    draw_ln_text_r(cr, !strcmp(g_wf.f_mac, "perm") ? "Hardware" : "Per-network",
                   g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.0, rx + rw - pad, ry, with_alpha(g_pal.fg, 0.90 * a));
    ry += row_s;

    draw_ln_text_l(cr, "IP Mode", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.0, rx + pad, ry, with_alpha(g_pal.fg, 0.78 * a));
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ rx + rw - pad - 90.0, ry - 10.0, 90.0, 20.0, HIT_WF_TOGGLE, 4 };
    draw_ln_text_r(cr, !strcmp(g_wf.f_ip_mode, "static") ? "Static" : "DHCP",
                   g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.0, rx + rw - pad, ry, with_alpha(g_pal.fg, 0.90 * a));
    ry += row_s - 4.0;

    double fw = rw - pad * 2.0;
    if (!strcmp(g_wf.f_ip_mode, "static")) {
        wf_draw_input(cr, rx + pad, ry, fw * 0.48, 22.0, g_wf.f_ip4, "192.168.1.50/24",
                      g_wf.focus_field == 1, false, false, a, 1);
        wf_draw_input(cr, rx + pad + fw * 0.52, ry, fw * 0.48, 22.0, g_wf.f_gw, "192.168.1.1",
                      g_wf.focus_field == 2, false, false, a, 2);
        ry += 26.0;
    }
    wf_draw_input(cr, rx + pad, ry, fw, 22.0, g_wf.f_dns, "Custom DNS (e.g. 1.1.1.1)",
                  g_wf.focus_field == 3, false, false, a, 3);

    double bh = 25.0, by = col_bot - pad - bh;
    double bw = (fw - 12.0) / 3.0;
    wf_draw_btn(cr, rx + pad, by, bw, bh, "Copy", false, a, HIT_WF_ACT, 7);
    wf_draw_btn(cr, rx + pad + bw + 6.0, by, bw, bh, "Forget", false, a, HIT_WF_ACT, 8);
    wf_draw_btn(cr, rx + pad + (bw + 6.0) * 2.0, by, bw, bh, "Save", true, a, HIT_WF_ACT, 9);
}

static void draw_wifi_body(cairo_t *cr, double x, double y, double w, double h, double a) {
    wf_detect_hw_local();
    wf_tick_anims();
    bool portal = wf_portal_needed() && g_wf.view == WF_VIEW_LIST;
    double vp = wf_ease_out((anim_now_sec() - g_wf.view_anim_t0) / 0.22);
    double va = a * vp;
    double vy_off = (1.0 - vp) * 8.0 * (double)(g_wf.view_anim_dir >= 0 ? 1 : -1);

    /* Flat header (no bg/box behind back or refresh icons). */
    double hy = y + 20.0;
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x + WF_PAD - 2.0, y + 6.0, 24.0, 26.0, HIT_WF_BACK, 0 };
    draw_ln_text_c(cr, "\uf060", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   10.2, x + WF_PAD + 6.0, hy, with_alpha(g_pal.fg, 0.80 * a));
    draw_ln_text_l(cr, "Wi-Fi", g_cfg.font_serif, PANGO_WEIGHT_BOLD, PANGO_STYLE_ITALIC,
                   15.0, x + WF_PAD + 22.0, hy, with_alpha(g_pal.fg, a));

    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x + w - WF_PAD - 64.0, y + 6.0, 24.0, 26.0, HIT_WF_REFRESH, 0 };
    cairo_save(cr);
    cairo_translate(cr, x + w - WF_PAD - 52.0, hy);
    if (g_wf.scanning || g_wf.connecting) cairo_rotate(cr, g_wf.spin_angle);
    draw_ln_text_c(cr, "\uf021", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   9.6, 0.0, 0.0, with_alpha(g_pal.fg, (g_wf.scanning || g_wf.connecting ? 1.0 : 0.72) * a));
    cairo_restore(cr);

    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x + w - WF_PAD - 36.0, hy - 10.0, 36.0, 20.0, HIT_WF_RADIO, 0 };
    wf_draw_toggle_p(cr, x + w - WF_PAD - 34.0, hy - 9.0, 34.0, 18.0, g_wf.radio_p, a);

    double col_top = y + 40.0;
    if (g_wf.portal_p > 0.01 && g_wf.view == WF_VIEW_LIST) {
        double bx = x + WF_PAD, bw = w - WF_PAD * 2.0, bh = 38.0 * g_wf.portal_p;
        double pa = a * g_wf.portal_p;
        cairo_save(cr);
        cairo_rectangle(cr, bx - 1.0, col_top - 1.0, bw + 2.0, bh + 2.0);
        cairo_clip(cr);
        wf_stroke_card(cr, bx, col_top, bw, 38.0, pa);
        draw_ln_text_c(cr, "\U000f0928", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       12.0, bx + 20.0, col_top + 19.0, with_alpha(g_pal.fg, pa));
        draw_ln_text_l(cr, "Sign in required", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                       8.8, bx + 38.0, col_top + 13.0, with_alpha(g_pal.fg, pa));
        char ubuf[56];
        truncate_utf8_cp(g_wf.portal_url[0] ? g_wf.portal_url : g_wf.opt114_url, ubuf, sizeof(ubuf), 42, 39);
        draw_ln_text_l(cr, ubuf, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       7.4, bx + 38.0, col_top + 26.5, with_alpha(g_pal.fg, 0.56 * pa));
        wf_draw_btn(cr, bx + bw - 166.0, col_top + 7.0, 88.0, 24.0, "Open Login", true, pa, HIT_WF_PORTAL_OPEN, 0);
        wf_draw_btn(cr, bx + bw - 72.0, col_top + 7.0, 62.0, 24.0, "Recheck", false, pa, HIT_WF_PORTAL_CHECK, 0);
        cairo_restore(cr);
        col_top += (38.0 + 10.0) * g_wf.portal_p;
    }

    double col_bot = y + h - 30.0;
    double lx = x + WF_PAD, lw = 240.0;
    double rx = lx + lw + 18.0, rw = w - WF_PAD * 2.0 - lw - 18.0;

    cairo_save(cr);
    cairo_translate(cr, 0.0, vy_off);
    if (g_wf.view == WF_VIEW_LIST) {
        set_color(cr, with_alpha(g_pal.fg, 0.10 * va));
        cairo_rectangle(cr, lx + lw + 9.0, col_top, WF_LINE_W, col_bot - col_top);
        cairo_fill(cr);
        wf_draw_list_view(cr, lx, lw, rx, rw, col_top, col_bot, portal, va);
    } else if (g_wf.view == WF_VIEW_SAVED) {
        wf_draw_saved_view(cr, lx, w - WF_PAD * 2.0, col_top, col_bot, va);
    } else if (g_wf.view == WF_VIEW_DETAILS) {
        wf_draw_details_view(cr, lx, lw, rx, rw, col_top, col_bot, va);
    } else {
        wf_draw_form_view(cr, lx, lw, rx, rw, col_top, col_bot, va);
    }
    cairo_restore(cr);

    /* Footer bar with real detected hardware label on right. */
    double fy = y + h - 13.0;
    const char *hint = g_wf.view == WF_VIEW_LIST
                     ? (portal ? "\u2191\u2193 select \u00b7 enter connect \u00b7 o open portal \u00b7 r recheck \u00b7 esc back"
                               : "\u2191\u2193 select \u00b7 enter connect \u00b7 r rescan \u00b7 h hidden \u00b7 esc back")
                     : g_wf.view == WF_VIEW_SAVED ? "enter connect \u00b7 d details \u00b7 f forget \u00b7 esc back"
                     : g_wf.view == WF_VIEW_DETAILS ? "tab next \u00b7 enter save \u00b7 esc back"
                     : "tab next \u00b7 ctrl+s show password \u00b7 esc cancel";
    draw_ln_text_l(cr, hint, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   7.2, x + WF_PAD, fy, with_alpha(g_pal.fg, 0.42 * a));
    draw_ln_text_r(cr, g_wf.hw_label, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   7.2, x + w - WF_PAD, fy, with_alpha(g_pal.fg, 0.48 * a));
}

static bool wf_handle_click(HitBox *h) {
    switch (h->kind) {
        case HIT_WF_BACK:
            if (g_wf.view != WF_VIEW_LIST) {
                wf_set_view(WF_VIEW_LIST, -1);
                g_wf.err_focus = false;
            } else {
                ln_switch_mode(4);
            }
            return true;
        case HIT_WF_REFRESH:
            g_wf.probe_fail_count = 0;
            g_wf.next_probe_ts = 0.0;
            g_wf.scanning = true;
            wf_spawn(1, 5, "scan", NULL, NULL);
            wf_refresh_all();
            g_dirty = true;
            return true;
        case HIT_WF_RADIO:
            wf_toggle_radio();
            return true;
        case HIT_WF_ROW:
            /* Single click immediately connects (or opens Details if already connected). */
            wf_activate_net(h->arg);
            return true;
        case HIT_WF_SAVED_ROW:
            if (h->arg < g_wf.nsaved) {
                WfSaved *s = &g_wf.saved[h->arg];
                g_wf.saved_sel = h->arg;
                if (!strcmp(g_wf.state, "COMPLETED") && g_wf.ssid[0] && !strcmp(s->ssid, g_wf.ssid)) {
                    wf_load_details_for(s->ssid);
                    wf_set_view(WF_VIEW_DETAILS, 1);
                } else {
                    wf_prepare_saved_connect(s->ssid, s->sec, s->id);
                    wf_submit_connect();
                }
            }
            return true;
        case HIT_WF_PORTAL_OPEN:
            wf_open_portal_browser();
            return true;
        case HIT_WF_PORTAL_CHECK:
            g_wf.probe_fail_count = 0;
            g_wf.next_probe_ts = 0.0;
            wf_spawn(1, 4, "probe", NULL, NULL);
            return true;
        case HIT_WF_FIELD:
            if (h->arg == 99) g_wf.err_focus = true;
            else { g_wf.err_focus = false; g_wf.focus_field = h->arg; }
            g_dirty = true;
            return true;
        case HIT_WF_EYE:
            if (h->arg == 99) g_wf.err_show_pw = !g_wf.err_show_pw;
            else g_wf.show_pw = !g_wf.show_pw;
            g_dirty = true;
            return true;
        case HIT_WF_ADV:
            g_wf.adv_open = !g_wf.adv_open;
            g_dirty = true;
            return true;
        case HIT_WF_OPT:
            if (h->arg == 0) snprintf(g_wf.f_eap, sizeof(g_wf.f_eap), "PEAP");
            else if (h->arg == 1) snprintf(g_wf.f_eap, sizeof(g_wf.f_eap), "TTLS");
            else if (h->arg == 2) snprintf(g_wf.f_phase2, sizeof(g_wf.f_phase2), "MSCHAPV2");
            else if (h->arg == 3) snprintf(g_wf.f_phase2, sizeof(g_wf.f_phase2), "PAP");
            else if (h->arg == 4) snprintf(g_wf.f_phase2, sizeof(g_wf.f_phase2), "GTC");
            else if (h->arg == 10) snprintf(g_wf.f_sec, sizeof(g_wf.f_sec), "WPA2");
            else if (h->arg == 11) snprintf(g_wf.f_sec, sizeof(g_wf.f_sec), "Open");
            else if (h->arg == 12) snprintf(g_wf.f_sec, sizeof(g_wf.f_sec), "802.1X");
            g_dirty = true;
            return true;
        case HIT_WF_TOGGLE:
            if (h->arg == 0) g_wf.f_autoconnect = !g_wf.f_autoconnect;
            else if (h->arg == 1) g_wf.f_hidden = !g_wf.f_hidden;
            else if (h->arg == 2) {
                if (!strcmp(g_wf.f_band, "auto")) snprintf(g_wf.f_band, sizeof(g_wf.f_band), "5g");
                else if (!strcmp(g_wf.f_band, "5g")) snprintf(g_wf.f_band, sizeof(g_wf.f_band), "2g");
                else if (!strcmp(g_wf.f_band, "2g")) snprintf(g_wf.f_band, sizeof(g_wf.f_band), "6g");
                else snprintf(g_wf.f_band, sizeof(g_wf.f_band), "auto");
            } else if (h->arg == 3) {
                snprintf(g_wf.f_mac, sizeof(g_wf.f_mac), !strcmp(g_wf.f_mac, "perm") ? "rand" : "perm");
            } else if (h->arg == 4) {
                snprintf(g_wf.f_ip_mode, sizeof(g_wf.f_ip_mode), !strcmp(g_wf.f_ip_mode, "static") ? "dhcp" : "static");
            }
            g_dirty = true;
            return true;
        case HIT_WF_ERR_ACT:
            if (h->arg == 0) {
                wf_prepare_saved_connect(g_wf.err_ssid, g_wf.f_sec[0] ? g_wf.f_sec : "WPA2", -1);
                snprintf(g_wf.f_psk, sizeof(g_wf.f_psk), "%s", g_wf.err_pw);
                g_wf.f_autoconnect = true;
                wf_submit_connect();
            } else if (h->arg == 1) {
                char kv[320];
                snprintf(kv, sizeof(kv), "ssid=%s\nsubject=%s\n",
                         g_wf.err_ssid[0] ? g_wf.err_ssid : g_wf.ssid, g_wf.last_err_detail);
                wf_spawn(1, 5, "trust-cert", NULL, kv);
            } else if (h->arg == 2) {
                snprintf(g_wf.last_err, sizeof(g_wf.last_err), "none");
                wf_set_view(WF_VIEW_LIST, -1);
            } else if (h->arg == 3) {
                wf_spawn(1, 5, "renew", NULL, NULL);
            } else if (h->arg == 4) {
                wf_spawn(1, 5, "use-dns", "1.1.1.1", NULL);
            }
            g_dirty = true;
            return true;
        case HIT_WF_ACT:
            if (h->arg == 1) {
                wf_load_details_for(g_wf.ssid);
                wf_set_view(WF_VIEW_DETAILS, 1);
            } else if (h->arg == 2) {
                wf_spawn(1, 5, "disconnect", NULL, NULL);
            } else if (h->arg == 3) {
                g_wf.f_ssid[0] = 0; g_wf.f_psk[0] = 0; g_wf.f_ident[0] = 0; g_wf.f_pass[0] = 0;
                snprintf(g_wf.f_sec, sizeof(g_wf.f_sec), "WPA2");
                g_wf.f_hidden = true; g_wf.f_saved_id = -1; g_wf.focus_field = 0;
                wf_set_view(WF_VIEW_HIDDEN, 1);
            } else if (h->arg == 4) {
                wf_set_view(WF_VIEW_SAVED, 1);
                g_wf.saved_sel = 0; g_wf.saved_scroll = 0;
            } else if (h->arg == 6) {
                wf_submit_connect();
            } else if (h->arg == 7) {
                wf_copy_diag();
            } else if (h->arg == 8) {
                wf_forget_ssid(g_wf.f_ssid, g_wf.f_saved_id);
            } else if (h->arg == 9) {
                wf_save_details();
            } else if (h->arg == 10) {
                wf_copy_text(g_wf.portal_url[0] ? g_wf.portal_url : g_wf.opt114_url);
            } else if (h->arg >= 100 && h->arg < 200) {
                int idx = h->arg - 100;
                if (idx < g_wf.nsaved) {
                    wf_load_details_for(g_wf.saved[idx].ssid);
                    wf_set_view(WF_VIEW_DETAILS, 1);
                }
            } else if (h->arg >= 200 && h->arg < 300) {
                int idx = h->arg - 200;
                if (idx < g_wf.nsaved)
                    wf_forget_ssid(g_wf.saved[idx].ssid, g_wf.saved[idx].id);
            }
            g_dirty = true;
            return true;
        default:
            return false;
    }
}

static void wf_scroll_by(int steps) {
    if (g_wf.view == WF_VIEW_LIST) {
        int vis = wf_portal_needed() ? 4 : 5;
        int max_s = g_wf.nnets > vis ? g_wf.nnets - vis : 0;
        g_wf.scroll += steps;
        if (g_wf.scroll < 0) g_wf.scroll = 0;
        if (g_wf.scroll > max_s) g_wf.scroll = max_s;
        g_dirty = true;
    } else if (g_wf.view == WF_VIEW_SAVED) {
        int max_s = g_wf.nsaved > 5 ? g_wf.nsaved - 5 : 0;
        g_wf.saved_scroll += steps;
        if (g_wf.saved_scroll < 0) g_wf.saved_scroll = 0;
        if (g_wf.saved_scroll > max_s) g_wf.saved_scroll = max_s;
        g_dirty = true;
    }
}

#endif
