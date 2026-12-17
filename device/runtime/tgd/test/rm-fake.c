#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/system_properties.h>

uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

int __system_property_get(const char *name, char *value) {
    char path[256];
    snprintf(path, sizeof path, "props/%s", name);
    value[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(value, PROP_VALUE_MAX, f)) value[0] = 0;
    fclose(f);
    value[strcspn(value, "\n")] = 0;
    return (int)strlen(value);
}

int __system_property_set(const char *name, const char *value) {
    FILE *f = fopen("props.log", "a");
    if (!f) return -1;
    fprintf(f, "%s=%s\n", name, value);
    return fclose(f);
}

int radio_hooked(void) { abort(); }
int radio_ready(void) { abort(); }
int radio_park(int ms, const volatile int *stop) { (void)ms; (void)stop; abort(); }
int __wrap_radio_load(const char *hook, const volatile int *stop) { (void)hook; (void)stop; abort(); }
