#include "generation.h"
#include "radio.h"
#include "tg_contract.h"
#include "tg_radiomanager_contract.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { INVALID = -1, INCOMPLETE = -2 };

static int read_error(void) {
    return errno == ENOENT || errno == ENODEV || errno == ENXIO || errno == EAGAIN || errno == EINTR ? INCOMPLETE : INVALID;
}

static int number(int dir, const char *name, int base) {
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return read_error();
    char text[24], *end;
    ssize_t n = read(fd, text, sizeof text);
    int error = n < 0 ? read_error() : 0;
    close(fd);
    if (error) return error;
    if (!n || (n == 1 && text[0] == '\n') || (n == 3 && !memcmp(text, "-1\n", 3) && !strcmp(name, "devnum"))) return INCOMPLETE;
    if (n < 2 || n >= (ssize_t)sizeof text || text[n - 1] != '\n') return -1;
    text[n - 1] = 0;
    if (strspn(text, base == 16 ? "0123456789abcdefABCDEF" : "0123456789") != (size_t)n - 1) return -1;
    long v = strtol(text, &end, base);
    return end == text + n - 1 && v >= 0 && v <= 65535 ? (int)v : -1;
}

int generation_read(generation *out) {
    DIR *dir = opendir(TG_PATH_USB_SYSFS);
    if (!dir) { fprintf(stderr, "radio: cannot read USB topology: %s\n", strerror(errno)); return INVALID; }
    int count = 0, hub = 0, partial = 0;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) {
            if (errno) { fprintf(stderr, "radio: USB directory scan failed: %s\n", strerror(errno)); count = INVALID; }
            break;
        }
        if (e->d_name[0] == '.' || strchr(e->d_name, ':')) continue;
        int fd = openat(dirfd(dir), e->d_name, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
        if (fd < 0) {
            if (read_error() == INCOMPLETE) { partial = 1; continue; }
            fprintf(stderr, "radio: cannot open USB port %s: %s\n", e->d_name, strerror(errno));
            count = INVALID;
            break;
        }
        int vendor = number(fd, "idVendor", 16), product = number(fd, "idProduct", 16);
        int bus = number(fd, "busnum", 10), device = number(fd, "devnum", 10);
        int config = vendor == 0x2ca3 && product == 0x1020 ? number(fd, "bConfigurationValue", 10) : 1;
        close(fd);
        if (vendor == INVALID || product == INVALID || bus == INVALID || device == INVALID || config == INVALID ||
            !bus || device > 127 || config > 255) {
            fprintf(stderr, "radio: invalid USB attributes at %s: vid=%d pid=%d bus=%d dev=%d config=%d\n",
                    e->d_name, vendor, product, bus, device, config);
            count = INVALID;
            break;
        }
        if (vendor == INCOMPLETE || product == INCOMPLETE) { partial = 1; continue; }
        if (bus == INCOMPLETE || device <= 0 || config <= 0) partial = 1;
        char root[24];
        snprintf(root, sizeof root, "usb%d", bus);
        if (!strcmp(root, e->d_name) && device == 1) hub = 1;
        enum stage stage;
        if (vendor == 0x2ca3 && product == 0x0040) stage = ROM;
        else if (vendor == 0x18d1 && product == 0xd00d) stage = BOOTLOADER;
        else if (vendor == 0x2ca3 && product == 0x1020) stage = RUNTIME;
        else if (!strcmp(e->d_name, TG_RM_USB_BOOT_PORT) || !strcmp(e->d_name, TG_RM_USB_RUNTIME_PORT)) {
            fprintf(stderr, "radio: unexpected USB identity %04x:%04x at %s\n", vendor, product, e->d_name);
            count = INVALID;
            break;
        } else continue;
        const char *port = stage == RUNTIME ? TG_RM_USB_RUNTIME_PORT : TG_RM_USB_BOOT_PORT;
        int expected = stage == RUNTIME ? TG_RM_USB_RUNTIME_BUS : TG_RM_USB_BOOT_BUS;
        if (count) {
            fprintf(stderr, "radio: ambiguous USB devices at %s #%d and %s #%d\n", out->port, out->device, e->d_name, device);
            count = INVALID;
            break;
        }
        if (strcmp(e->d_name, port) || (bus != INCOMPLETE && bus != expected)) {
            fprintf(stderr, "radio: misplaced USB device %04x:%04x at %s bus=%d (expected %s bus=%d)\n",
                    vendor, product, e->d_name, bus, port, expected);
            count = INVALID;
            break;
        }
        *out = (generation){ .stage = stage, .bus = bus, .device = device, .config = config };
        strcpy(out->port, e->d_name);
        count = 1;
    }
    closedir(dir);
    if (count == INVALID) return INVALID;
    if (partial) return INCOMPLETE;
    if (!count && !hub) { fprintf(stderr, "radio: empty USB topology\n"); return INVALID; }
    return count;
}

int generation_reused(const generation *a, const generation *b) {
    return a->bus == b->bus && a->device == b->device;
}

int generation_same(const generation *a, const generation *b) {
    return generation_reused(a, b) && !strcmp(a->port, b->port) && a->stage == b->stage && a->config == b->config;
}

int generation_wait(const generation *old, generation *out, enum stage stage, int ms) {
    uint64_t start = now_us(), end = start + (uint64_t)ms * 1000;
    const char *want = stage == ROM ? "ROM" : "runtime";
    generation loader;
    int partial = 0, empty = 0;
    do {
        int seen = generation_read(out);
        if (seen == INVALID) return -1;
        if (seen == INCOMPLETE) ++partial;
        else if (!seen) ++empty;
        else if (!old || !generation_same(old, out)) {
            if (old && generation_reused(old, out)) {
                fprintf(stderr, "radio: %s wait: reused USB address %s #%d\n", want, out->port, out->device);
                return -1;
            }
            if (out->stage == stage) {
                fprintf(stderr, "radio: %s %s #%d after %llu us (%d incomplete, %d absent)\n", want, out->port,
                        out->device, (unsigned long long)(now_us() - start), partial, empty);
                return 0;
            }
            if (stage != RUNTIME || !old || old->stage != ROM || out->stage != BOOTLOADER) {
                fprintf(stderr, "radio: %s wait: unexpected stage %d at %s #%d\n", want, out->stage, out->port, out->device);
                return -1;
            }
            loader = *out;
            fprintf(stderr, "radio: bootloader %s #%d after %llu us\n", loader.port, loader.device,
                    (unsigned long long)(now_us() - start));
            old = &loader;
        }
        usleep(TG_RM_USB_POLL_MS * 1000);
    } while (now_us() < end);
    fprintf(stderr, "radio: %s timeout at %d ms (%d incomplete, %d absent)\n", want, ms, partial, empty);
    return -1;
}
