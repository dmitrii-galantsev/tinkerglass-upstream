#include "tg_contract.h"
#include "tg_radiomanager_contract.h"
#include <unistd.h>
#undef TG_PATH_USB_SYSFS
#undef TG_PATH_USB_NODES
#undef TG_PATH_RADIO_RESET
#undef TG_PATH_RADIO_POWER_1
#undef TG_PATH_RADIO_POWER_2
#undef TG_GFSK_RESET
#undef TG_GFSK_AMPLIFIER
#undef TG_GFSK_SYNC
#define TG_PATH_USB_SYSFS "sys"
#define TG_PATH_USB_NODES "nodes"
#define TG_PATH_RADIO_RESET "reset"
#define TG_PATH_RADIO_POWER_1 "power1"
#define TG_PATH_RADIO_POWER_2 "power2"
#define TG_GFSK_RESET "remote"
#define TG_GFSK_AMPLIFIER "amp"
#define TG_GFSK_SYNC "sync"
#define usleep fake_sleep
int fake_sleep(useconds_t time);
