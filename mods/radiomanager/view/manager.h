#ifndef RM_MANAGER_H
#define RM_MANAGER_H
#include "generation.h"

int manager_safe(void);
int radio_load(const char *hook, const volatile int *stop);
int radio_restore(int analog);
int radio_stable(int analog, const generation *expected);
int gfsk_quiet(void);
int gfsk_back(void);
int gfsk_running(void);

#endif
