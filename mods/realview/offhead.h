#ifndef RV_OFFHEAD_H
#define RV_OFFHEAD_H

#include "proximity.h"
#include "tg_radio_session.h"

typedef struct {
    void *manager;
    void (*permission)(void *, int);
    void (*toggle)(void *);
    int (*arm_hook)(rv_hook *, char *, size_t);
    int (*restore_hook)(rv_hook *);
    rv_hook hook;
    int used, need_hook;
    uint64_t until;
    char reason[64];
} offhead;

static int idle_bench(void) {
    static const char prefix[] = "safe=1\nstate=safe\nconnected=0\nmotors=0\nboot=";
    char guard[sizeof prefix + 37], boot[38];
    struct stat st;
    struct timespec now;
    int fd = open(TG_PATH_DATA "/" TG_RV_GUARD, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && read(fd, guard, sizeof guard) == sizeof guard - 1;
    close(fd);
    if (!ok || memcmp(guard, prefix, sizeof prefix - 1) || clock_gettime(CLOCK_REALTIME, &now)) return 0;
    int64_t age = (now.tv_sec - st.st_mtim.tv_sec) * 1000000000LL + now.tv_nsec - st.st_mtim.tv_nsec;
    if (age < 0 || age > TG_RV_GUARD_MS * 1000000LL) return 0;
    fd = open(TG_PATH_BOOT_ID, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ok = read(fd, boot, sizeof boot) == 37 && !memcmp(guard + sizeof prefix - 1, boot, 37);
    close(fd);
    if (!ok || !access(TG_PATH_RUN "/" TG_FILE_GUI_HIDE, F_OK)) return 0;
    fd = open(TG_PATH_DATA, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return 0;
    tg_rc_state s;
    ok = !tg_rc_read(fd, &s) && !s.front && !s.owner && !s.ticket && !s.obligations &&
         !s.draining && !s.recovering && tg_rc_live(&s);
    close(fd);
    return ok;
}

static int offhead_hook_arm(rv_hook *h, char *why, size_t len) {
    return rv_hook_install(h, TG_RV_APP_UTIL, TG_RV_GET_AWAY, TG_RV_LV_STATE, why, len);
}

static int offhead_hook_restore(rv_hook *h) { return rv_hook_restore(h); }

static int offhead_refuse(offhead *b, const char *why) {
    snprintf(b->reason, sizeof b->reason, "%s", why);
    return -1;
}

static int offhead_step(offhead *b, int request, int state, int safe, uint64_t now) {
    if (!request) b->used = 0;
    if (b->until) {
        if (request && state == 0 && safe && now < b->until) return 0;
        if (b->permission) b->permission(b->manager, 0);
        if (b->hook.patched && (!b->restore_hook || b->restore_hook(&b->hook)))
            return offhead_refuse(b, "proximity hook restore failed");
        b->until = 0;
        return 2;
    }
    if (!request || b->used) return 0;
    b->used = 1;
    b->reason[0] = 0;
    if (state != 0) return offhead_refuse(b, "Real View is not off");
    if (!safe) return offhead_refuse(b, "aircraft guard, radio or view not safe");
    if (!b->manager || !b->toggle) return offhead_refuse(b, "view manager or toggle symbol missing");
    if (b->need_hook) {
        if (!b->arm_hook) return offhead_refuse(b, "proximity hook unavailable");
        if (b->arm_hook(&b->hook, b->reason, sizeof b->reason)) {
            if (!b->reason[0]) offhead_refuse(b, "proximity hook unavailable");
            return -1;
        }
    }
    b->until = now + TG_RV_PERMIT_MS;
    if (b->permission) b->permission(b->manager, 1);
    b->toggle(b->manager);
    return 1;
}

static void offhead_poll(offhead *b, const tg_host *h, int request, int type, void *vst, int state) {
    if (!request && !b->used && !b->until) return;
    uint64_t now = 0;
    int safe = request && !tg_rc_now(&now) && idle_bench();
    if (request && !b->used) {
        *b = (offhead){0};
        b->arm_hook = offhead_hook_arm;
        b->restore_hook = offhead_hook_restore;
        if (type == 1) {
            b->need_hook = 1;
            void *(*get)(void) = dlsym(RTLD_DEFAULT, "_ZN16VirtualLvManager11getInstanceEv");
            b->permission = dlsym(RTLD_DEFAULT, "_ZN16VirtualLvManager27setVirtualLvTurnOnPermittedEb");
            if (!b->permission) b->permission = dlsym(RTLD_DEFAULT, "_ZN16VirtualLvManager27setVirtualLvTurnOnPermittedEi");
            if (!b->permission) b->permission = dlsym(RTLD_DEFAULT, "_ZN16VirtualLvManager27setVirtualLvTurnOnPermittedEh");
            b->toggle = dlsym(RTLD_DEFAULT, "_ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv");
            if (safe && get && b->permission) b->manager = get();
        } else if (type == 0) {
            b->manager = vst;
            b->toggle = dlsym(RTLD_DEFAULT, "_ZN10VstManager29triggerNormalVstToggleRequestEv");
        }
    }
    int action = offhead_step(b, request, state, safe, now);
    if (action < 0) TG_LOG(h, TG_WARN, "off-head start refused: %s", b->reason[0] ? b->reason : "check aircraft guard, radio, closed view and symbols");
    if (action == 1) TG_LOG(h, TG_INFO, "requested type %d once, %s", type, type == 1 ? "proximity hook armed" : "no hook");
    if (action == 2) TG_LOG(h, TG_INFO, "restored off-head start state, VST state %d", state);
}
#endif
