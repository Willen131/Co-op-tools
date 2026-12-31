// Purpose: GPUI local command wire format and C adapter
// Entry: coop_dispatch_frame_v1
// Layer: L3 plugin SDK
// Thread: UI thread for dispatch, any for frame inspection
// Ownership: All buffers borrowed during call
// License: GPL-3.0
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    COOP_HEADER_BYTES = 20,
    COOP_MAX_PAYLOAD = 1048576,
    COOP_SUMMON = 1, COOP_DISMISS = 2, COOP_TRIM = 3, COOP_POWER = 4,
    COOP_ACK = 32768
};
// Pass a pointer to a live coop::CommandBus. Returns reply byte count or zero
// for bad input / short output. Invalid frames never trigger callbacks.
size_t coop_dispatch_frame_v1(void* bus, const uint8_t* frame, size_t size,
                              uint8_t* reply, size_t capacity);
#ifdef __cplusplus
}
#endif
