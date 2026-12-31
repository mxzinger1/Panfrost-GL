#ifndef GD_TARGET_H
#define GD_TARGET_H
#include <stdbool.h>
#include <stdint.h>
typedef struct GDTarget GDTarget;
int gd_target_send(GDTarget* target, int fd);
bool gd_present_can_fence(void);
bool gd_present_can_fence_fd(void);
int gd_present_create_fence_fd(uint64_t* create_ns, uint64_t* flush_ns);
void* gd_present_create_fence(uint64_t* create_ns, uint64_t* flush_ns);
bool gd_present_wait_fence(void* fence);
void gd_present_destroy_fence(void* fence);
#endif
