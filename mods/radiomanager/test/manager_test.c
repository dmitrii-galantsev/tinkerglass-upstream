#define main manager_main
#include "../manager.c"
#undef main
#include "../view/radio.h"
#include <assert.h>
#include <sys/wait.h>

enum fault {
    OK, NO_STOP, NO_START, NO_GFSK, NO_ROM, SAME_ROM, SAME_RUNTIME, MOVE, UNSTABLE, LOST_AGENT,
    BAD_GUARD, STALE, FLYING, BAD_FD, WRONG_LOCK, BAD_LEASE, BAD_ROLE, LOSS_AT_RESET, MISSING_RESET,
    NO_AUTH, WRONG_BOOT, EXTRA_DEVICE, MISSING_ID, UNCONFIGURED, POWER_ERROR,
    ABSENT, ABSENT_NO_ROM, ABSENT_MOVED, LATE_ROM, ABSENT_AMBIG, ABSENT_UNREADABLE, EMPTY_SYSFS,
    LIVE_AUTH, PENDING, ROM_ONLY, GONE_AUTH, LOST_GFSK, LATE_PENDING, CONFIG_CHANGE,
    ENUM_WINDOWS, ROM_BLINK, HUBS_AFTER_ROM, ROM_DUPLICATE, ROM_MALFORMED, ROM_MOVED, ROM_UNSAFE,
    ROM_AGENT_LIVE, START_REJECTED, START_CHANGED, RUNTIME_WINDOW, REAL_TIMING, CROSS_NUMBER,
    FOREIGN_ROM, FOREIGN_RUNTIME, FOREIGN_LOADER, LOADER_EARLY, LOADER_REUSE, LOADER_REVERT, WRONG_STAGE,
    LOAD_TRACE, PRIOR_ROM, MATCHING_BOOT_NUMBER, START_UNSAFE, WRONG_ID, COMPETING
};
static enum fault fault;
static int running = 1, remote, starts, stops, gfsk_starts, loaded, passive;
static uint64_t elapsed, start_time;

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}

static void hubs(void) {
    unlink("sys/1-1");
    unlink("sys/2-1");
    unlink("sys/1-2");
    unlink("sys/2-2");
}

static void competing_runtime(void) {
    assert(!symlink("../other", "sys/2-1"));
    put("other/idVendor", "2ca3\n");
    put("other/idProduct", "1020\n");
    put("other/busnum", "2\n");
    put("other/devnum", "9\n");
    put("other/bConfigurationValue", "1\n");
}

static void usb(const char *pid, const char *device) {
    hubs();
    int runtime = !strcmp(pid, "1020\n");
    assert(!symlink("../dev", runtime ? "sys/2-1" : "sys/1-1"));
    put("dev/idVendor", !strcmp(pid, "d00d\n") ? "18d1\n" : "2ca3\n");
    put("dev/idProduct", pid);
    put("dev/busnum", runtime ? "2\n" : "1\n");
    put("dev/devnum", device);
    put("dev/bConfigurationValue", "1\n");
}

int __system_property_set(const char *name, const char *value) {
    assert(!passive);
    if (!strcmp(name, "dji.gfsk_agent_service")) {
        remote = *value == '1' && fault != NO_GFSK;
        gfsk_starts += *value == '1';
        return 0;
    }
    assert(!strcmp(name, "dji.sdrs_agent_service"));
    if (*value == '0') {
        ++stops;
        running = fault == NO_STOP;
        if (fault == LOSS_AT_RESET) put("." TG_PATH_RM_FOXHUNT_GUARD, "unsafe\n");
        if (fault == LATE_ROM) usb("0040\n", "10\n");
    } else {
        ++starts;
        start_time = elapsed;
        if (starts == 1 && (fault == START_REJECTED || fault == START_CHANGED || fault == START_UNSAFE)) {
            if (fault == START_CHANGED) usb("1020\n", "12\n");
            if (fault == START_UNSAFE) put("." TG_PATH_RM_FOXHUNT_GUARD, "unsafe\n");
            return -1;
        }
        running = fault != NO_START;
        if (fault == ENUM_WINDOWS || fault == HUBS_AFTER_ROM || fault == REAL_TIMING) {
            hubs();
            return 0;
        }
        usb("1020\n", fault == SAME_RUNTIME || fault == PRIOR_ROM ? "9\n" : fault == CROSS_NUMBER ? "10\n" : "12\n");
        if (fault == RUNTIME_WINDOW) put("dev/bConfigurationValue", "");
        if (fault == MOVE || fault == ABSENT_MOVED) put("dev/busnum", "1\n");
        if (fault == UNCONFIGURED) put("dev/bConfigurationValue", "0\n");
        if (fault == FOREIGN_RUNTIME) assert(!rename("sys/2-1", "sys/2-2"));
        if (fault == FOREIGN_LOADER || fault == LOADER_REUSE || fault == LOADER_REVERT) {
            usb("d00d\n", fault == LOADER_REUSE ? "10\n" : "11\n");
            if (fault == FOREIGN_LOADER) assert(!rename("sys/1-1", "sys/1-2"));
        }
    }
    return 0;
}

int __system_property_get(const char *name, char *value) {
    int gfsk = !strcmp(name, "init.svc.dji_gfsk_agent");
    assert(gfsk || !strcmp(name, "init.svc.dji_sdrs_agent"));
    strcpy(value, (gfsk ? remote : running) ? "running" : "stopped");
    return (int)strlen(value);
}

uint64_t now_us(void) { return elapsed; }
int fake_sleep(useconds_t time) {
    elapsed += time;
    if (fault == LOAD_TRACE) { usb("1020\n", "21\n"); return 0; }
    if (fault == REAL_TIMING) {
        if (!starts) {
            if (elapsed < 473395) hubs();
            else usb("0040\n", "43\n");
        } else if (elapsed - start_time < 200000) usb("d00d\n", "44\n");
        else if (elapsed - start_time < 400000) hubs();
        else if (elapsed - start_time < 500000) usb("1020\n", "22\n");
        return 0;
    }
    if (starts && fault == LOADER_REVERT) {
        if (elapsed - start_time <= 50000) usb("0040\n", "10\n");
        else usb("1020\n", "12\n");
    }
    if (starts && (fault == FOREIGN_LOADER || fault == LOADER_REUSE)) usb("1020\n", "12\n");
    if (!starts && stops && (fault == ENUM_WINDOWS || fault == ROM_BLINK || fault == HUBS_AFTER_ROM)) {
        if (elapsed == 20000 && fault == ENUM_WINDOWS) put("dev/bConfigurationValue", "0\n");
        else if (elapsed < 40000 || elapsed >= 70000) hubs();
        else {
            usb("0040\n", "10\n");
            if (elapsed < 50000 && fault == ENUM_WINDOWS) assert(!unlink("dev/devnum"));
        }
        return 0;
    }
    if (starts && fault == ENUM_WINDOWS && elapsed - start_time >= 50000) {
        usb("1020\n", "12\n");
        if (elapsed - start_time < 100000) put("dev/bConfigurationValue", "0\n");
    }
    if (starts && fault == RUNTIME_WINDOW) put("dev/bConfigurationValue", "1\n");
    if (time == 20000 && stops && !running && fault != NO_ROM && fault != ABSENT_NO_ROM) {
        usb("0040\n", fault == SAME_ROM || fault == MATCHING_BOOT_NUMBER ? "9\n" : "10\n");
        if (fault == ROM_DUPLICATE) assert(!symlink("../dev", "sys/1-4"));
        if (fault == ROM_MALFORMED) put("dev/devnum", "wrong\n");
        if (fault == ROM_MOVED) put("dev/busnum", "2\n");
        if (fault == FOREIGN_ROM) assert(!rename("sys/1-1", "sys/1-2"));
        if (fault == LOADER_EARLY) usb("d00d\n", "11\n");
        if (fault == WRONG_STAGE) { assert(!rename("sys/1-1", "sys/2-1")); put("dev/busnum", "2\n"); }
        if (fault == WRONG_ID) put("dev/idProduct", "0041\n");
        if (fault == COMPETING) competing_runtime();
        if (fault == ROM_UNSAFE) put("." TG_PATH_RM_FOXHUNT_GUARD, "unsafe\n");
        if (fault == ROM_AGENT_LIVE) running = 1;
        if (fault == ABSENT_AMBIG) assert(!symlink("../dev", "sys/1-4"));
        if (fault == ABSENT_UNREADABLE) assert(!unlink("dev/devnum"));
    } else if (!starts && stops && elapsed > 20000 && ((fault >= ROM_DUPLICATE && fault <= ROM_MOVED) || fault == COMPETING || fault == WRONG_ID)) {
        unlink("sys/1-4");
        usb("0040\n", "10\n");
    }
    if ((starts || passive) && fault == UNSTABLE) usb("1020\n", "13\n");
    if ((starts || passive) && fault == CONFIG_CHANGE) put("dev/bConfigurationValue", "2\n");
    if ((starts || passive) && fault == LOST_AGENT) running = 0;
    if (fault == LOST_GFSK) remote = 0;
    if (fault == LATE_PENDING) put("." TG_PATH_DATA "/" TG_FILE_RADIO_PENDING, "pending");
    return 0;
}

int radio_hooked(void) { abort(); }
int radio_park(int ms, const volatile int *stop) { (void)ms; (void)stop; abort(); }
int radio_ready(void) { abort(); }
int __wrap_radio_load(const char *hook, const volatile int *stop) {
    assert(strstr(hook, TG_FILE_RM_HOOK) && !stop);
    ++loaded;
    return 0;
}

static void guard(const tg_rc_state *s) {
    char text[192], boot[38];
    if (s->owner == TG_RC_ANALOG) {
        uint64_t now;
        assert(!tg_rc_now(&now));
        snprintf(text, sizeof text, "%" PRIu64 " %" PRIu64 " %d\n", s->grant, fault == STALE ? 0 : now, fault != BAD_GUARD);
        put("." TG_PATH_RM_ANALOG_GUARD, text);
        if (fault == FLYING) put("." TG_PATH_RM_ANALOG_FLYING, "");
        else unlink("." TG_PATH_RM_ANALOG_FLYING);
    } else {
        FILE *f = fopen(TG_PATH_BOOT_ID, "r");
        assert(f && fgets(boot, sizeof boot, f) && !fclose(f));
        if (fault == WRONG_BOOT) boot[0] = 'x';
        snprintf(text, sizeof text, "safe=1\nstate=safe\nconnected=0\nmotors=%d\nboot=%s", fault == BAD_GUARD, boot);
        put("." TG_PATH_RM_FOXHUNT_GUARD, text);
        if (fault == STALE) assert(!utimensat(AT_FDCWD, "." TG_PATH_RM_FOXHUNT_GUARD, (struct timespec[2]){{0,0},{1,0}}, 0));
    }
}

static void check(int lock, tg_rc_state s, char *op, enum fault which, int success) {
    fault = which;
    passive = !strcmp(op, "reconcile");
    if (!passive) guard(&s);
    else {
        unlink("." TG_PATH_RM_ANALOG_GUARD);
        unlink("." TG_PATH_RM_FOXHUNT_GUARD);
    }
    usb("1020\n", fault == REAL_TIMING ? "21\n" : "9\n");
    if (fault >= ABSENT && fault <= EMPTY_SYSFS) hubs();
    if (fault == EMPTY_SYSFS) assert(!rename("sys/usb1", "no-hub"));
    if (fault == ROM_ONLY || fault == SAME_ROM || fault == PRIOR_ROM) usb("0040\n", "9\n");
    if (passive && fault == UNCONFIGURED) put("dev/bConfigurationValue", "0\n");
    if (fault == PENDING) put("." TG_PATH_DATA "/" TG_FILE_RADIO_PENDING, "pending");
    if (fault == MISSING_ID) assert(!unlink("dev/devnum"));
    if (fault == EXTRA_DEVICE) assert(!symlink("../dev", "sys/1-4"));
    else unlink("sys/1-4");
    if (fault == MISSING_RESET) unlink("reset"); else put("reset", "1");
    if (fault == POWER_ERROR) put("power2", "?"); else unlink("power2");
    int auth = open("." TG_PATH_RUN "/" TG_FILE_RADIO_AUTHORITY, O_RDWR | O_CREAT | O_TRUNC, 0600);
    char b[96];
    int n = tg_rc_authority_line(b, sizeof b, &s, getpid());
    assert(auth >= 0 && write(auth, b, n) == n);
    uint64_t now;
    assert(!tg_rc_now(&now));
    struct flock beat = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_len = now };
    if ((!passive && fault != NO_AUTH) || fault == LIVE_AUTH) assert(!fcntl(auth, F_SETLK, &beat));
    if (fault == GONE_AUTH) assert(!unlink("." TG_PATH_RUN "/" TG_FILE_RADIO_AUTHORITY));
    pid_t p = fork();
    assert(p >= 0);
    if (!p) {
        remote = passive && fault != NO_GFSK;
        if (passive && fault == NO_START) running = 0;
        char role[32], lease[32];
        snprintf(role, sizeof role, "%" PRIu64, fault == BAD_ROLE ? 3 - s.owner : s.owner);
        snprintf(lease, sizeof lease, "%" PRIu64, s.lease + (fault == BAD_LEASE));
        char *args[] = { "radiomanager", op, role, lease, NULL };
        if (fault == BAD_FD) lock = open("reset", O_RDONLY);
        if (fault == WRONG_LOCK) lock = open("." TG_PATH_DATA "/" TG_FILE_RADIO_LOCK, O_RDWR);
        assert(dup2(lock, LEASE_FD) == LEASE_FD);
        int rc = manager_main(4, args);
        if ((!rc) != success) { fprintf(stderr, "unexpected %s result %d for fault %d\n", op, rc, fault); _exit(1); }
        if (success && !strcmp(op, "restore")) assert(stops == 1 && starts == (fault == START_REJECTED ? 2 : 1) && gfsk_starts == (s.owner == TG_RC_ANALOG));
        if (fault >= ROM_DUPLICATE && fault <= ROM_AGENT_LIVE) assert(!starts);
        if (fault == START_CHANGED || fault == HUBS_AFTER_ROM || fault == START_UNSAFE) assert(starts == 1);
        if (fault == ENUM_WINDOWS || fault == ROM_BLINK) assert(start_time >= 40000 && start_time < 70000);
        if (fault == REAL_TIMING) assert(start_time >= 473395 && start_time <= 523395);
        if (fault == FOREIGN_ROM || fault == LOADER_EARLY || fault == WRONG_STAGE || fault == COMPETING || fault == WRONG_ID) assert(!starts);
        if (success && !strcmp(op, "load")) assert(loaded == 1);
        if (passive) {
            tg_rc_state after;
            assert(!stops && !starts && !loaded && !gfsk_starts);
            int snapshot = open("." TG_PATH_DATA, O_DIRECTORY | O_RDONLY);
            assert(snapshot >= 0 && !tg_rc_read(snapshot, &after) && !memcmp(&s, &after, sizeof s));
            close(snapshot);
            FILE *pin = fopen("reset", "r");
            assert(pin && fgetc(pin) == '1' && fgetc(pin) == EOF && !fclose(pin));
            if (success) assert(elapsed >= TG_LIMIT_RM_STABLE_MS * UINT64_C(1000));
        }
        if (fault == LOSS_AT_RESET || fault == NO_STOP || fault == MISSING_RESET || fault == SAME_ROM || fault == NO_ROM) assert(!starts);
        if ((fault >= BAD_GUARD && fault <= BAD_ROLE) || fault == NO_AUTH || fault == WRONG_BOOT) assert(!stops && !loaded && !gfsk_starts);
        _exit(0);
    }
    int st;
    assert(waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    close(auth);
    if (fault == EMPTY_SYSFS) assert(!rename("no-hub", "sys/usb1"));
    if (fault == PENDING || fault == LATE_PENDING) assert(!unlink("." TG_PATH_DATA "/" TG_FILE_RADIO_PENDING));
}

static void reconcile_cases(int dir, int lock, tg_rc_state s) {
    check(lock, s, "reconcile", OK, 0);
    s.boot ^= 1;
    assert(!tg_rc_write(dir, &s));
    check(lock, s, "reconcile", OK, 1);
    check(lock, s, "reconcile", GONE_AUTH, 1);
    enum fault faults[] = { BAD_FD, WRONG_LOCK, BAD_ROLE, BAD_LEASE, LIVE_AUTH, PENDING, LATE_PENDING, NO_START,
                            LOST_AGENT, UNSTABLE, CONFIG_CHANGE, ROM_ONLY, UNCONFIGURED, ABSENT, EXTRA_DEVICE, MISSING_ID };
    for (size_t i = 0; i < sizeof faults / sizeof faults[0]; ++i) check(lock, s, "reconcile", faults[i], 0);
    check(lock, s, "reconcile", NO_GFSK, s.owner != TG_RC_ANALOG);
    check(lock, s, "reconcile", LOST_GFSK, s.owner != TG_RC_ANALOG);
    s.draining = 0;
    assert(!tg_rc_write(dir, &s));
    check(lock, s, "reconcile", OK, 0);
    s.draining = 1;
    s.obligations ^= 1;
    assert(!tg_rc_write(dir, &s));
    check(lock, s, "reconcile", OK, 0);
    s.obligations ^= 1;
    s.boot = 0;
    assert(!tg_rc_write(dir, &s));
    check(lock, s, "reconcile", OK, 0);
    s.boot = tg_rc_boot();
    assert(!tg_rc_write(dir, &s));
}

int main(void) {
    assert(!mkdir("other", 0700));
    assert(!mkdir("sys/usb1", 0700));
    put("sys/usb1/idVendor", "1d6b\n");
    put("sys/usb1/idProduct", "0002\n");
    put("sys/usb1/busnum", "1\n");
    put("sys/usb1/devnum", "1\n");
    fault = LOAD_TRACE;
    generation before, rom, after;
    usb("1020\n", "20\n");
    assert(generation_read(&before) == 1 && before.bus == 2 && before.device == 20);
    usb("0040\n", "41\n");
    assert(!generation_wait(&before, &rom, ROM, 1000) && rom.bus == 1 && rom.device == 41);
    usb("d00d\n", "42\n");
    assert(!generation_wait(&rom, &after, RUNTIME, 1000) && after.bus == 2 && after.device == 21);
    elapsed = 0;
    int dir = open("." TG_PATH_DATA, O_DIRECTORY | O_RDONLY);
    assert(dir >= 0 && !tg_rc_provision(dir));
    tg_rc_state s;
    assert(!tg_rc_read(dir, &s) && !tg_rc_update(dir, &s, TG_RC_START, TG_RC_NONE, tg_rc_boot()));
    for (int role = TG_RC_ANALOG; role <= TG_RC_FOXHUNT; ++role) {
        assert(!tg_rc_update(dir, &s, TG_RC_REQUEST, role, 0));
        assert(!tg_rc_update(dir, &s, TG_RC_ACCEPT, role, s.ticket));
        int lock = tg_rc_update(dir, &s, TG_RC_TAKE, role, role == TG_RC_ANALOG);
        assert(lock >= 0);
        check(lock, s, "load", OK, 1);
        check(lock, s, "restore", REAL_TIMING, 1);
        check(lock, s, "restore", PRIOR_ROM, 1);
        check(lock, s, "restore", MATCHING_BOOT_NUMBER, 1);
        check(lock, s, "restore", CROSS_NUMBER, 1);
        for (int f = FOREIGN_ROM; f <= WRONG_STAGE; ++f) check(lock, s, "restore", f, 0);
        check(lock, s, "restore", OK, 1);
        check(lock, s, "restore", ENUM_WINDOWS, 1);
        check(lock, s, "restore", ROM_BLINK, 1);
        check(lock, s, "restore", RUNTIME_WINDOW, 1);
        check(lock, s, "restore", START_REJECTED, 1);
        check(lock, s, "restore", START_CHANGED, 0);
        check(lock, s, "restore", WRONG_ID, 0);
        check(lock, s, "restore", COMPETING, 0);
        if (role == TG_RC_FOXHUNT) check(lock, s, "restore", START_UNSAFE, 0);
        for (int f = HUBS_AFTER_ROM; f <= ROM_AGENT_LIVE; ++f)
            if (f != ROM_UNSAFE || role == TG_RC_FOXHUNT) check(lock, s, "restore", f, 0);
        check(lock, s, "restore", ABSENT, 1);
        check(lock, s, "restore", CONFIG_CHANGE, 0);
        for (int f = ABSENT_NO_ROM; f <= EMPTY_SYSFS; ++f) check(lock, s, "restore", f, 0);
        check(lock, s, "unknown", OK, 0);
        for (int f = NO_STOP; f <= POWER_ERROR; f++) {
            if ((f == NO_GFSK || f == FLYING) && role != TG_RC_ANALOG) continue;
            if ((f == LOSS_AT_RESET || f == WRONG_BOOT) && role != TG_RC_FOXHUNT) continue;
            check(lock, s, "restore", f, 0);
        }
        if (role == TG_RC_FOXHUNT) check(lock, s, "quiet", OK, 0);
        assert(!tg_rc_update(dir, &s, TG_RC_REQUEST, 3 - role, 0));
        check(lock, s, "load", OK, 0);
        check(lock, s, "restore", OK, 1);
        tg_rc_state interrupted = s;
        interrupted.boot ^= 1;
        assert(!tg_rc_write(dir, &interrupted));
        assert(!tg_rc_update(dir, &interrupted, TG_RC_DRAIN, TG_RC_NONE, 0));
        assert(!interrupted.ticket && !interrupted.target && interrupted.lease == s.lease);
        check(lock, interrupted, "reconcile", OK, 1);
        check(lock, interrupted, "reconcile", UNSTABLE, 0);
        assert(!tg_rc_write(dir, &s));
        assert(!tg_rc_update(dir, &s, TG_RC_CANCEL, 3 - role, s.ticket));
        close(lock);
        lock = tg_rc_update(dir, &s, TG_RC_RECOVER, role, s.lease);
        assert(lock >= 0);
        check(lock, s, "load", OK, 0);
        check(lock, s, "restore", OK, 1);
        assert(!tg_rc_update(dir, &s, TG_RC_DRAIN, TG_RC_NONE, 0));
        check(lock, s, "restore", OK, 1);
        reconcile_cases(dir, lock, s);
        close(lock);
        assert(!tg_rc_update(dir, &s, TG_RC_CONFIRM, role, s.lease));
        assert(!tg_rc_update(dir, &s, TG_RC_YIELD, role, s.grant));
        assert(!tg_rc_update(dir, &s, TG_RC_START, TG_RC_NONE, tg_rc_boot()));
    }
}
