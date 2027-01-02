/*
 * fioren-volume — zero-fork native ALSA volume controller for /usr/local/bin/volume.
 *
 * Uses exact cubic Master (round-up) + PCM (trim) dB stepping matching fioren-bar
 * so every 1% keypress is exact (0..100..0) and runs in < 1 ms even while held.
 * Falls back to wpctl only when already muted (on `up`), for `mute`/`micmute`,
 * or if no ALSA playback element is present.
 */
#define _GNU_SOURCE
#include <alsa/asoundlib.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static bool read_line_small(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = (fgets(buf, (int)cap, f) != NULL);
    fclose(f);
    if (!ok) return false;
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
        buf[--n] = '\0';
    return n > 0;
}

static bool has_pipewire_sock(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char p[256];
    if (rt && rt[0])
        snprintf(p, sizeof(p), "%s/pipewire-0", rt);
    else
        snprintf(p, sizeof(p), "/tmp/runtime-%u/pipewire-0", (unsigned)getuid());
    struct stat st;
    return stat(p, &st) == 0 && S_ISSOCK(st.st_mode);
}

static void exec_wpctl(char *const argv[]) {
    execvp("wpctl", argv);
    const char *home = getenv("HOME");
    if (home && home[0]) {
        char nix_wp[256];
        snprintf(nix_wp, sizeof(nix_wp), "%s/.nix-profile/bin/wpctl", home);
        execv(nix_wp, argv);
    }
}

static void spawn_unmute_pw(void) {
    if (!has_pipewire_sock()) return;
    /* Double-fork so init/subreaper adopts wpctl and fioren-volume never leaves a zombie. */
    pid_t pid = fork();
    if (pid == 0) {
        pid_t gpid = fork();
        if (gpid == 0) {
            char *const args[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "0", NULL };
            exec_wpctl(args);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0) {}
    }
}

static bool open_alsa(snd_mixer_t **omx, snd_mixer_elem_t **om, snd_mixer_elem_t **op, snd_mixer_elem_t **oc) {
    static const char *names[] = { "Master", "Speaker", "PCM", NULL };
    static const char *cap_names[] = { "Capture", "Mic", "Internal Mic", NULL };
    snd_mixer_selem_id_t *sid = NULL;
    snd_mixer_selem_id_alloca(&sid);
    for (int card = 0; card < 32; card++) {
        char idp[64], cid[64] = "";
        snprintf(idp, sizeof(idp), "/proc/asound/card%d/id", card);
        if (!read_line_small(idp, cid, sizeof(cid))) continue;
        if (!strcmp(cid, "acp") || !strcmp(cid, "HDMI")) continue;
        char cname[16];
        snprintf(cname, sizeof(cname), "hw:%d", card);
        snd_mixer_t *mx = NULL;
        if (snd_mixer_open(&mx, 0) < 0) continue;
        if (snd_mixer_attach(mx, cname) < 0 ||
            snd_mixer_selem_register(mx, NULL, NULL) < 0 ||
            snd_mixer_load(mx) < 0) {
            snd_mixer_close(mx);
            continue;
        }
        snd_mixer_elem_t *elem = NULL;
        for (int i = 0; names[i]; i++) {
            snd_mixer_selem_id_set_index(sid, 0);
            snd_mixer_selem_id_set_name(sid, names[i]);
            elem = snd_mixer_find_selem(mx, sid);
            if (elem && snd_mixer_selem_has_playback_volume(elem)) break;
            elem = NULL;
        }
        if (!elem) {
            snd_mixer_close(mx);
            continue;
        }
        snd_mixer_elem_t *pelem = NULL;
        if (strcmp(snd_mixer_selem_get_name(elem), "PCM") != 0) {
            snd_mixer_selem_id_set_index(sid, 0);
            snd_mixer_selem_id_set_name(sid, "PCM");
            pelem = snd_mixer_find_selem(mx, sid);
            if (pelem && !snd_mixer_selem_has_playback_volume(pelem))
                pelem = NULL;
        }
        snd_mixer_elem_t *celem = NULL;
        for (int i = 0; cap_names[i]; i++) {
            snd_mixer_selem_id_set_index(sid, 0);
            snd_mixer_selem_id_set_name(sid, cap_names[i]);
            celem = snd_mixer_find_selem(mx, sid);
            if (celem && snd_mixer_selem_has_capture_switch(celem)) break;
            celem = NULL;
        }
        *omx = mx;
        *om = elem;
        *op = pelem;
        *oc = celem;
        return true;
    }
    return false;
}

static int read_pct(snd_mixer_elem_t *elem, snd_mixer_elem_t *pelem) {
    long vmin = 0, vmax = 100, vcur = 0;
    snd_mixer_selem_get_playback_volume_range(elem, &vmin, &vmax);
    if (snd_mixer_selem_get_playback_volume(elem, SND_MIXER_SCHN_FRONT_LEFT, &vcur) < 0)
        return -1;
    long db_min = 0, db_max = 0, db_cur = 0;
    if (snd_mixer_selem_get_playback_dB_range(elem, &db_min, &db_max) == 0 &&
        db_max > db_min &&
        snd_mixer_selem_get_playback_dB(elem, SND_MIXER_SCHN_FRONT_LEFT, &db_cur) == 0) {
        bool at_floor = (vcur <= vmin);
        long db_rel = db_cur - db_max;
        if (pelem) {
            long pmin = 0, pmax = 100, pcur = 0;
            long pdb_min = 0, pdb_max = 0, pdb_cur = 0;
            snd_mixer_selem_get_playback_volume_range(pelem, &pmin, &pmax);
            if (snd_mixer_selem_get_playback_volume(pelem, SND_MIXER_SCHN_FRONT_LEFT, &pcur) == 0)
                at_floor = at_floor && (pcur <= pmin);
            if (snd_mixer_selem_get_playback_dB_range(pelem, &pdb_min, &pdb_max) == 0 &&
                snd_mixer_selem_get_playback_dB(pelem, SND_MIXER_SCHN_FRONT_LEFT, &pdb_cur) == 0) {
                long prel = pdb_cur - pdb_max;
                if (prel < 0) db_rel += prel;
            }
        }
        if (at_floor) return 0;
        if (db_rel > 0) db_rel = 0;
        int pct = (int)lround(pow(10.0, (double)db_rel / 6000.0) * 100.0);
        return pct < 0 ? 0 : (pct > 100 ? 100 : pct);
    }
    if (vmax <= vmin) return 0;
    int pct = (int)lround((double)(vcur - vmin) * 100.0 / (double)(vmax - vmin));
    return pct < 0 ? 0 : (pct > 100 ? 100 : pct);
}

static void set_pct(snd_mixer_elem_t *elem, snd_mixer_elem_t *pelem, int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    long vmin = 0, vmax = 100;
    snd_mixer_selem_get_playback_volume_range(elem, &vmin, &vmax);
    long db_min = 0, db_max = 0;
    if (snd_mixer_selem_get_playback_dB_range(elem, &db_min, &db_max) == 0 && db_max > db_min) {
        if (pct <= 0) {
            snd_mixer_selem_set_playback_volume_all(elem, vmin);
            if (pelem) {
                long pmin = 0, pmax = 100;
                snd_mixer_selem_get_playback_volume_range(pelem, &pmin, &pmax);
                snd_mixer_selem_set_playback_volume_all(pelem, pmin);
            }
            return;
        }
        double want_db = (double)db_max + 6000.0 * log10((double)pct / 100.0);
        double m_db = want_db;
        if (m_db < (double)db_min) m_db = (double)db_min;
        if (m_db > (double)db_max) m_db = (double)db_max;
        long want_l = (long)llround(m_db);
        long old_db = 0;
        snd_mixer_selem_get_playback_dB(elem, SND_MIXER_SCHN_FRONT_LEFT, &old_db);
        if (!pelem) {
            snd_mixer_selem_set_playback_dB_all(elem, want_l, 0);
            return;
        }
        long pmin = 0, pmax = 0;
        if (snd_mixer_selem_get_playback_dB_range(pelem, &pmin, &pmax) != 0) {
            snd_mixer_selem_set_playback_dB_all(elem, want_l, 0);
            return;
        }
        long new_m_raw = 0, target_db = want_l;
        if (snd_mixer_selem_ask_playback_dB_vol(elem, want_l, 1, &new_m_raw) == 0 &&
            snd_mixer_selem_ask_playback_vol_dB(elem, new_m_raw, &target_db) == 0) {
            long rem = (long)llround(want_db) - target_db;
            long target_pcm = pmax + rem;
            if (target_pcm < pmin) target_pcm = pmin;
            if (target_pcm > pmax) target_pcm = pmax;
            long pcmin = 0, pcmax = 0;
            snd_mixer_selem_get_playback_volume_range(pelem, &pcmin, &pcmax);
            bool floor_bump = (target_db <= db_min && target_pcm <= pmin && pcmax > pcmin);
            /* Anti-spike order: trim PCM before raising Master; drop Master before raising PCM. */
            if (target_db > old_db) {
                if (floor_bump) snd_mixer_selem_set_playback_volume_all(pelem, pcmin + 1);
                else snd_mixer_selem_set_playback_dB_all(pelem, target_pcm, 0);
                snd_mixer_selem_set_playback_volume_all(elem, new_m_raw);
            } else {
                snd_mixer_selem_set_playback_volume_all(elem, new_m_raw);
                if (floor_bump) snd_mixer_selem_set_playback_volume_all(pelem, pcmin + 1);
                else snd_mixer_selem_set_playback_dB_all(pelem, target_pcm, 0);
            }
        } else {
            snd_mixer_selem_set_playback_dB_all(elem, want_l, 1);
        }
    } else if (vmax > vmin) {
        long nv = vmin + (long)llround((double)(vmax - vmin) * (double)pct / 100.0);
        snd_mixer_selem_set_playback_volume_all(elem, nv);
    }
}

int main(int argc, char **argv) {
    const char *cmd = (argc > 1) ? argv[1] : "get";
    if (!strcmp(cmd, "mute")) {
        if (has_pipewire_sock()) {
            char *const args[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL };
            exec_wpctl(args);
        }
        snd_mixer_t *mx = NULL;
        snd_mixer_elem_t *m = NULL, *p = NULL, *c = NULL;
        if (open_alsa(&mx, &m, &p, &c) && snd_mixer_selem_has_playback_switch(m)) {
            int sw = 1;
            snd_mixer_selem_get_playback_switch(m, SND_MIXER_SCHN_FRONT_LEFT, &sw);
            snd_mixer_selem_set_playback_switch_all(m, sw ? 0 : 1);
            snd_mixer_close(mx);
            return 0;
        }
        if (mx) snd_mixer_close(mx);
        fprintf(stderr, "fioren-volume: no playback switch\n");
        return 1;
    }
    if (!strcmp(cmd, "micmute")) {
        if (has_pipewire_sock()) {
            char *const args[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", "toggle", NULL };
            exec_wpctl(args);
        }
        snd_mixer_t *mx = NULL;
        snd_mixer_elem_t *m = NULL, *p = NULL, *c = NULL;
        if (open_alsa(&mx, &m, &p, &c) && c) {
            int sw = 1;
            snd_mixer_selem_get_capture_switch(c, SND_MIXER_SCHN_FRONT_LEFT, &sw);
            snd_mixer_selem_set_capture_switch_all(c, sw ? 0 : 1);
            snd_mixer_close(mx);
            return 0;
        }
        if (mx) snd_mixer_close(mx);
        fprintf(stderr, "fioren-volume: no capture switch\n");
        return 1;
    }

    int delta = 0;
    if (!strcmp(cmd, "up")) delta = 1;
    else if (!strcmp(cmd, "down")) delta = -1;
    else if (strcmp(cmd, "get") != 0) {
        fprintf(stderr, "usage: volume up|down|mute|micmute|get\n");
        return 1;
    }

    snd_mixer_t *mx = NULL;
    snd_mixer_elem_t *m = NULL, *p = NULL, *c = NULL;
    if (open_alsa(&mx, &m, &p, &c)) {
        if (delta > 0 && snd_mixer_selem_has_playback_switch(m)) {
            int sw = 1;
            snd_mixer_selem_get_playback_switch(m, SND_MIXER_SCHN_FRONT_LEFT, &sw);
            if (sw == 0) {
                snd_mixer_selem_set_playback_switch_all(m, 1);
                spawn_unmute_pw();
            }
        }
        int cur = read_pct(m, p);
        if (delta == 0) {
            printf("%d%%\n", cur >= 0 ? cur : 0);
        } else if (cur >= 0) {
            set_pct(m, p, cur + delta);
        }
        snd_mixer_close(mx);
        return 0;
    }

    if (has_pipewire_sock()) {
        if (delta > 0) {
            char *const args[] = { "wpctl", "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SINK@", "1%+", NULL };
            exec_wpctl(args);
        } else if (delta < 0) {
            char *const args[] = { "wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "1%-", NULL };
            exec_wpctl(args);
        } else {
            char *const args[] = { "wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@", NULL };
            exec_wpctl(args);
        }
    }
    fprintf(stderr, "fioren-volume: no Master mixer control\n");
    return 1;
}
