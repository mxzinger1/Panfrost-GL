#ifndef GD_X11_WIRE_H
#define GD_X11_WIRE_H
#include <stdint.h>
#include "target.h"
typedef struct GDWire GDWire;
typedef struct { uint32_t id,red,green,blue; unsigned depth; } GDVisual;
typedef struct {unsigned type;uint32_t window,pixmap,serial;uint64_t ust,msc;unsigned width,height;} GDWireEvent;
GDWire* gd_wire_open(const char* display_name);
void gd_wire_close(GDWire* wire);
unsigned gd_wire_visuals(GDWire*,GDVisual* out,unsigned count);
uint32_t gd_wire_id(GDWire*);
int gd_wire_geometry(GDWire*,uint32_t drawable,unsigned* width,unsigned* height,unsigned* depth);
int gd_wire_select(GDWire*,uint32_t window,uint32_t event_id);
int gd_wire_import(GDWire*,uint32_t window,uint32_t pixmap,unsigned width,unsigned height,unsigned depth,GDTarget*);
uint32_t gd_wire_create_fence(GDWire*,uint32_t window);
void gd_wire_destroy_fence(GDWire*,uint32_t sync_id);
/* Takes ownership of egl_fence even on failure. */
int gd_wire_present(GDWire*,uint32_t window,uint32_t pixmap,uint32_t serial,
                    int interval,uint64_t msc,uint32_t sync_id,void* egl_fence);
bool gd_wire_supports_fence_fd(GDWire*);
/* Takes ownership of fence_fd even on failure. */
int gd_wire_present_fd(GDWire*,uint32_t window,uint32_t pixmap,uint32_t serial,
                       int interval,int fence_fd);
int gd_wire_free_pixmap(GDWire*,uint32_t pixmap);
/* timeout_ms=0 polls; events are consumed by the single GLX display lock owner. */
int gd_wire_event(GDWire*,GDWireEvent*,int timeout_ms);
int gd_wire_barrier(GDWire*);
int gd_wire_publish_driver(GDWire*,uint32_t window,const char* gpu);
const char* gd_wire_error(GDWire*);
#endif
