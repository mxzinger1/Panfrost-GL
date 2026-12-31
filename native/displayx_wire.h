#ifndef GD_DISPLAYX_WIRE_H
#define GD_DISPLAYX_WIRE_H
#include <stdbool.h>
#include <stdint.h>
#include "target.h"

typedef struct GDDisplayX GDDisplayX;

GDDisplayX* gd_displayx_open(void);
void gd_displayx_close(GDDisplayX* dx);
int gd_displayx_create(GDDisplayX* dx, uint8_t id, uint32_t window, uint32_t present_mode,
                       GDTarget* const* targets, uint32_t count);
/* Takes ownership of fence_fd even on failure. */
int gd_displayx_present(GDDisplayX* dx, uint8_t id, uint32_t index, uint64_t present_id, int fence_fd);
int gd_displayx_destroy(GDDisplayX* dx, uint8_t id);
/* timeout_ms=0 polls non-blocking. Returns >0 if a message was processed, 0 on timeout, -1 on error. */
int gd_displayx_poll(GDDisplayX* dx, int timeout_ms, uint8_t expected_id,
                     uint32_t* completed_mask, bool* reset_requested);
const char* gd_displayx_error(GDDisplayX* dx);

#endif
