#ifndef RM_GENERATION_H
#define RM_GENERATION_H

enum stage { ROM, BOOTLOADER, RUNTIME };
typedef struct {
    char port[256];
    int bus, device, config;
    enum stage stage;
} generation;

int generation_read(generation *out);
int generation_wait(const generation *old, generation *out, enum stage stage, int ms);
int generation_same(const generation *a, const generation *b);
int generation_reused(const generation *a, const generation *b);

#endif
