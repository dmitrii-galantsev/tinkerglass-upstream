#ifndef FOXHUNT_RECEIVER_SERVICE_H
#define FOXHUNT_RECEIVER_SERVICE_H
#include <stdint.h>
int foxhunt_receiver_serve_at(const char *dir, volatile int *stop, uint64_t grant);
int foxhunt_receiver_recover(void);
int foxhunt_receiver_recover_at(const char *dir);
#endif
