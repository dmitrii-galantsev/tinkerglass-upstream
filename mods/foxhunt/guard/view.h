#ifndef FH_VIEW_H
#define FH_VIEW_H

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "tg_status.h"
#include "snapshot.h"

#define FH_VST_NORMAL_TOGGLE "_ZN10VstManager29triggerNormalVstToggleRequestEv"
#define FH_VST_VIRTUAL_TOGGLE "_ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv"
#define FH_VST_SET_TYPE "_ZN10VstManager15setVstTypeAsyncE19LIVEVIEW_VST_TYPE_t24VST_TYPE_SWITCH_SOURCE_E"
/* DJI's own gs_set_vst_type passes source 0; source 1 makes doSetVstTypeParam clear the mode. */
#define FH_VST_SET_TYPE_SOURCE 0

/* DJI's Real View has two types: 0 is cameras only, 1 adds the virtual screen. The hunt asks for
 * type 0 when it opens the view itself and falls back to the user's configured type if the setter
 * is missing or DJI forbids type 0, restoring the type only when it was changed. A view someone
 * else already opened is accepted as either type. */
typedef struct {
    void *vst, *lv;
    int (*state)(void *);
    int (*type)(void *);
    int (*set_type)(void *, int, int);
    void (*normal)(void *);
    void (*virtual_toggle)(void *);
    int owned, user_type, how, want, changed, requested;
} fh_view;

static int view_ready(const fh_view *v) {
    const int t = v->type(v->vst);
    return t == 0 || t == 1;
}

static int view_on(const fh_view *v) {
    return v->state(v->vst) == 1 && view_ready(v);
}

/* 1: already on (any type, not ours). 0: starting; view_advance sends the type's toggle once the
 * configured type matches. -1: unavailable. */
static int view_begin(fh_view *v) {
    if (!v->vst || !v->state || !v->type) return -1;
    const int state = v->state(v->vst);
    if (state == 1) return view_ready(v) ? 1 : -1;
    if (state || !view_ready(v) || !v->normal) return -1;
    v->user_type = v->type(v->vst);
    v->how = v->user_type ? 2 : 1;
    v->want = v->user_type;
    v->owned = 1;
    v->requested = 0;
    v->changed = 0;
    if (v->user_type == 1 && v->set_type && !v->set_type(v->vst, 0, FH_VST_SET_TYPE_SOURCE)) {
        v->how = 1;
        v->want = 0;
        v->changed = 1;
    }
    return 0;
}

static void view_advance(fh_view *v) {
    if (!v->owned || v->requested) return;
    if (v->state(v->vst) != 0 || v->type(v->vst) != v->want) return;
    if (v->want == 0) v->normal(v->vst);
    else if (v->lv && v->virtual_toggle) v->virtual_toggle(v->lv);
    else return;
    v->requested = 1;
}

/* Type 0 was refused: switch the type to 1 (if needed) and prepare its virtual toggle. */
static int view_fallback(fh_view *v) {
    if (!v->owned || v->how != 1 || !v->lv || !v->virtual_toggle) return -1;
    v->how = 2;
    v->want = 1;
    v->requested = 0;
    if (v->type(v->vst) != 1) {
        if (!v->set_type || v->set_type(v->vst, 1, FH_VST_SET_TYPE_SOURCE)) return -1;
    }
    v->changed = v->user_type != 1;
    return 0;
}

static int view_try(fh_view *v, uint64_t deadline) {
    while (mono_ms() < deadline) {
        view_advance(v);
        if (view_on(v)) return 1;
        usleep(TG_VIEW_POLL_MS * 1000);
    }
    view_advance(v);
    return view_on(v);
}

/* Put the user's VST type back after the view closes, verifying the getter and logging it. */
static int view_restore_type(fh_view *v) {
    if (!v->changed || !v->set_type) return 0;
    const int rc = v->set_type(v->vst, v->user_type, FH_VST_SET_TYPE_SOURCE);
    const int now = v->type ? v->type(v->vst) : -1;
    v->changed = 0;
    if (rc || (now >= 0 && now != v->user_type)) {
        NOTE(TG_WARN, "Real View closed: restoring user's VST type %d failed (rc %d, now %d)", v->user_type, rc, now);
        return -1;
    }
    NOTE(TG_INFO, "Real View closed: user's VST type restored to %d", now);
    return 0;
}

static void view_end(fh_view *v) {
    if (!v->owned) return;
    if (view_on(v)) {
        if (v->how == 2) {
            if (v->lv && v->virtual_toggle) v->virtual_toggle(v->lv);
        } else {
            v->normal(v->vst);
        }
        uint64_t end = mono_ms() + TG_VIEW_START_MS;
        while (view_on(v) && mono_ms() < end) usleep(TG_VIEW_POLL_MS * 1000);
    }
    if (v->changed && v->set_type) {
        if (v->state(v->vst) == 0) view_restore_type(v);
        else {
            /* DJI refused the close: the view is still ON and its type stays temporary until it goes
             * off later (someone else's toggle, the bench close or DJI itself); then put the type back. */
            NOTE(TG_WARN, "Real View did not close: view left ON at type %d; user's VST type %d will be restored when it turns off", v->want, v->user_type);
            while (v->state(v->vst) != 0) usleep(TG_VIEW_POLL_MS * 1000);
            view_restore_type(v);
        }
    }
    v->owned = v->requested = 0;
}

static int view_admit(int fd) {
    struct ucred cred;
    socklen_t size = sizeof cred;
    tg_status st;
    struct stat last = {0};
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) ||
        tg_status_load(TG_PATH_RUN "/" TG_VIEW_STATUS, &last, &st) != 1 || st.pid != cred.pid ||
        strcmp(st.shortv, "Hunt") || !tg_status_writer_alive(&st) || !fh_guard_safe(g_guard, NULL)) return 0;
    tg_rc_state s;
    int dir = fh_data();
    if (dir < 0) return 0;
    int ok = !tg_rc_read(dir, &s) && s.front == TG_RC_FOXHUNT && s.owner == TG_RC_FOXHUNT &&
             !s.recovering && !s.draining && !s.ticket && tg_rc_live(&s);
    close(dir);
    return ok;
}

static void view_serve(int fd) {
    struct pollfd p = { .fd = fd, .events = POLLIN };
    if (!view_admit(fd) || poll(&p, 1, 0)) return;
    void *(*vst)(void) = dlsym(RTLD_DEFAULT, "_ZN10VstManager11getInstanceEv");
    void *(*lv)(void) = dlsym(RTLD_DEFAULT, "_ZN16VirtualLvManager11getInstanceEv");
    void (*normal)(void *) = dlsym(RTLD_DEFAULT, FH_VST_NORMAL_TOGGLE);
    void (*virtual_toggle)(void *) = dlsym(RTLD_DEFAULT, FH_VST_VIRTUAL_TOGGLE);
    int (*set_type)(void *, int, int) = dlsym(RTLD_DEFAULT, FH_VST_SET_TYPE);
    fh_view v = { .vst = vst ? vst() : NULL, .lv = lv ? lv() : NULL,
        .state = dlsym(RTLD_DEFAULT, "_ZNK10VstManager11getVstStateEv"),
        .type = dlsym(RTLD_DEFAULT, "_ZNK10VstManager10getVstTypeEv"),
        .set_type = set_type, .normal = normal, .virtual_toggle = virtual_toggle };
    int start = view_begin(&v);
    if (start < 0) return;
    if (!start && !view_try(&v, mono_ms() + TG_VIEW_START_MS)) {
        if (view_fallback(&v) == 0 && view_try(&v, mono_ms() + TG_VIEW_START_MS))
            NOTE(TG_WARN, "Real View type 0 refused: trying type 1");
    }
    if (!view_on(&v)) {
        NOTE(TG_WARN, "Real View unavailable");
        view_end(&v);
        return;
    }
    NOTE(TG_INFO, "Real View %s", v.owned ? (v.how == 1 ? "opened in type 0" : "opened in type 1") : "already on");
    if (send(fd, "1", 1, MSG_NOSIGNAL) == 1) {
        while (!poll(&p, 1, TG_VIEW_POLL_MS)) {
            if (!view_on(&v)) { v.owned = 0; break; }
            if (!fh_guard_safe(g_guard, NULL)) break;
        }
    }
    if (v.owned) NOTE(TG_INFO, "Real View returning to stock");
    view_end(&v);
}

static void *view_main(void *arg) {
    (void)arg;
    struct sockaddr_un addr = { .sun_family = AF_UNIX, .sun_path = TG_PATH_RUN "/" TG_VIEW_SOCKET };
#ifdef TG_HOST
    const char *root = getenv("TG_ROOT");
    if (!root || snprintf(addr.sun_path, sizeof addr.sun_path, "%s%s/%s", root, TG_PATH_RUN, TG_VIEW_SOCKET) >= (int)sizeof addr.sun_path) return NULL;
#endif
    int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sock < 0) return NULL;
    unlink(addr.sun_path);
    if (!bind(sock, (struct sockaddr *)&addr, sizeof addr) && !listen(sock, 1)) {
        for (;;) {
            int fd = accept4(sock, NULL, NULL, SOCK_CLOEXEC);
            if (fd < 0 && errno == EINTR) continue;
            if (fd < 0) break;
            view_serve(fd);
            close(fd);
        }
    }
    NOTE(TG_WARN, "Real View unavailable: %s", strerror(errno));
    close(sock);
    return NULL;
}
#endif
