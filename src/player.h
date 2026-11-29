#pragma once

#include <math.h>
#include <stdlib.h>
#include "host.h"

static inline uint64_t map_read_ptr(uint64_t address) {
    return address && mem_guest_readable(address, 8) ? LD64(address) : 0;
}

static inline uint64_t map_player(void) {
    uint64_t module = map_read_ptr(0x7004728538ull);
    uint64_t scene = map_read_ptr(module + 0x1e8);
    uint64_t components = map_read_ptr(scene + 0x58);
    uint64_t resident = map_read_ptr(components + 13 * 8);
    if (!resident || !mem_guest_readable(resident + 0x20, 16)) return 0;
    unsigned count = LD32(resident + 0x20);
    uint64_t links = map_read_ptr(resident + 0x28);
    if (!links || count > 64) return 0;
    for (unsigned i = 0; i < count; i++) {
        uint64_t data = map_read_ptr(links + i * 0x70 + 8);
        uint64_t actor = map_read_ptr(data + 0x40);
        uint64_t name = map_read_ptr(actor + 0x218);
        if (name && mem_guest_readable(name, 7) && !memcmp((void *)(uintptr_t)name, "Player", 7))
            return actor;
    }
    return 0;
}
