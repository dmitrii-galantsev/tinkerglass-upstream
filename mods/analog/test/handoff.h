#ifndef ANALOG_TEST_HANDOFF_H
#define ANALOG_TEST_HANDOFF_H

int radio_load(const char *, const volatile int *);
int radio_stock(int);
int gfsk_quiet(void);
void gfsk_back(void);

static _Thread_local int (*verify)(void);
static _Thread_local const char *sim_hook;
static _Thread_local volatile int *sim_stop;

int service(const char *dir, const char *self, const char *hook, volatile int *stop, int control,
            const char *data_dir, int (*verify_stock)(void)) {
    sim_hook = hook;
    sim_stop = stop;
    verify = verify_stock;
    return analog_service(dir, self, stop, control, data_dir);
}

static int tg_rm_available(void) { return verify != NULL; }

static int tg_rm_run(int fd, enum tg_rc_role role, uint64_t lease, const char *operation) {
    if (fd < 0 || role != TG_RC_ANALOG || !lease) return -1;
    if (!strcmp(operation, "load")) return radio_load(sim_hook, sim_stop);
    if (!strcmp(operation, "quiet")) return gfsk_quiet();
    if (strcmp(operation, "restore")) return -1;
    gfsk_back();
    return !radio_stock(1) && verify && verify() ? 0 : -1;
}

#endif
