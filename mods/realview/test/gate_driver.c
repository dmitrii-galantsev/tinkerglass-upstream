/* Host driver for the E0c gate: run with gate_hook.so preloaded and a stand-in libew_gls.so
 * as a dependency. Prints the arm, observer, getter and restore results. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

int DuVSTEnableCondition_OnGetIsVSTSwitchPermitted(void *);
int DuVSTEnableCondition_updateVSTEnable(void *);
void DuVSTEnableCondition__Init(void *);
int fake_observed(void);
int fake_stored(void);
int fake_updates(void);
int fake_inited(void);
int fake_pushes(void);
int fake_push_last(void);

static int obj;

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    char why[128] = {0};
    int (*arm)(char *, size_t) = (int (*)(char *, size_t))dlsym(RTLD_DEFAULT, "gate_hook_arm");
    void (*restore)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "gate_hook_restore");
    int (*slots)(void) = (int (*)(void))dlsym(RTLD_DEFAULT, "gate_hook_slots");
    if (!arm || !restore) {
        printf("hook absent\n");
        return 0;
    }
    int r = arm(why, sizeof why);
    printf("arm1 %d %s\n", r, r ? why : "ok");
    DuVSTEnableCondition__Init(&obj);
    printf("inited %d\n", fake_inited());
    r = arm(why, sizeof why);
    printf("arm2 %d %s slots %d\n", r, r ? why : "ok", slots ? slots() : -1);
    printf("push %d last %d\n", fake_pushes(), fake_push_last());
    printf("observed %d stored %d updates %d\n", fake_observed(), fake_stored(), fake_updates());
    printf("get %d\n", DuVSTEnableCondition_OnGetIsVSTSwitchPermitted(&obj));
    printf("update %d\n", DuVSTEnableCondition_updateVSTEnable(&obj));
    restore();
    printf("restored observed %d stored %d\n", fake_observed(), fake_stored());
    printf("push2 %d last %d\n", fake_pushes(), fake_push_last());
    printf("get %d\n", DuVSTEnableCondition_OnGetIsVSTSwitchPermitted(&obj));
    return 0;
}
