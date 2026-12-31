#ifndef GLX_H
#define GLX_H

/* Local ABI declarations; applications continue to use their own Xlib headers.
 * GLX constants/prototypes adapted from brunodev85/gladio (LGPL-2.1).
 */
#include <GLES3/gl32.h>
#include "direct.h"
typedef unsigned long XID;
typedef XID Window, Pixmap, Font, VisualID;
typedef int Bool;
typedef struct _XDisplay Display;
typedef struct GDVisualOpaque Visual;
typedef struct { Visual* visual; VisualID visualid; int screen,depth,class;
    unsigned long red_mask,green_mask,blue_mask; int colormap_size,bits_per_rgb; } XVisualInfo;

/* GLX Types */
typedef XID GLXFBConfigID;
typedef struct __GLXFBConfigRec* GLXFBConfig;
typedef XID GLXContextID;
typedef struct __GLXcontextRec* GLXContext;
typedef XID GLXPixmap;
typedef XID GLXDrawable;
typedef XID GLXWindow;
typedef XID GLXPbuffer;
typedef void (* __GLXextFuncPtr)(void);
typedef XID GLXVideoCaptureDeviceNV;
typedef unsigned int GLXVideoDeviceNV;
typedef XID GLXVideoSourceSGIX;
typedef XID GLXFBConfigIDSGIX;
typedef struct __GLXFBConfigRec* GLXFBConfigSGIX;
typedef XID GLXPbufferSGIX;

/* GLX Enums */
#define GLX_EXTENSION_NAME "GLX"
#define GLX_VENDOR 0x1
#define GLX_VERSION 0x2
#define GLX_EXTENSIONS 0x3
#define GLX_PbufferClobber 0
#define GLX_BufferSwapComplete 1
#define __GLX_NUMBER_EVENTS 17
#define GLX_BAD_SCREEN 1
#define GLX_BAD_ATTRIBUTE 2
#define GLX_NO_EXTENSION 3
#define GLX_BAD_VISUAL 4
#define GLX_BAD_CONTEXT 5
#define GLX_BAD_VALUE 6
#define GLX_BAD_ENUM 7
#define GLX_WINDOW_BIT 0x00000001
#define GLX_PIXMAP_BIT 0x00000002
#define GLX_PBUFFER_BIT 0x00000004
#define GLX_RGBA_BIT 0x00000001
#define GLX_COLOR_INDEX_BIT 0x00000002
#define GLX_PBUFFER_CLOBBER_MASK 0x08000000
#define GLX_FRONT_LEFT_BUFFER_BIT 0x00000001
#define GLX_FRONT_RIGHT_BUFFER_BIT 0x00000002
#define GLX_BACK_LEFT_BUFFER_BIT 0x00000004
#define GLX_BACK_RIGHT_BUFFER_BIT 0x00000008
#define GLX_AUX_BUFFERS_BIT 0x00000010
#define GLX_DEPTH_BUFFER_BIT 0x00000020
#define GLX_STENCIL_BUFFER_BIT 0x00000040
#define GLX_ACCUM_BUFFER_BIT 0x00000080
#define GLX_DONT_CARE 0xFFFFFFFF
#define GLX_USE_GL 1
#define GLX_BUFFER_SIZE 2
#define GLX_LEVEL 3
#define GLX_RGBA 4
#define GLX_DOUBLEBUFFER 5
#define GLX_STEREO 6
#define GLX_AUX_BUFFERS 7
#define GLX_RED_SIZE 8
#define GLX_GREEN_SIZE 9
#define GLX_BLUE_SIZE 10
#define GLX_ALPHA_SIZE 11
#define GLX_DEPTH_SIZE 12
#define GLX_STENCIL_SIZE 13
#define GLX_ACCUM_RED_SIZE 14
#define GLX_ACCUM_GREEN_SIZE 15
#define GLX_ACCUM_BLUE_SIZE 16
#define GLX_ACCUM_ALPHA_SIZE 17
#define GLX_CONFIG_CAVEAT 0x20
#define GLX_X_VISUAL_TYPE 0x22
#define GLX_TRANSPARENT_TYPE 0x23
#define GLX_TRANSPARENT_INDEX_VALUE 0x24
#define GLX_TRANSPARENT_RED_VALUE 0x25
#define GLX_TRANSPARENT_GREEN_VALUE 0x26
#define GLX_TRANSPARENT_BLUE_VALUE 0x27
#define GLX_TRANSPARENT_ALPHA_VALUE 0x28
#define GLX_NONE 0x8000
#define GLX_SLOW_CONFIG 0x8001
#define GLX_TRUE_COLOR 0x8002
#define GLX_DIRECT_COLOR 0x8003
#define GLX_PSEUDO_COLOR 0x8004
#define GLX_STATIC_COLOR 0x8005
#define GLX_GRAY_SCALE 0x8006
#define GLX_STATIC_GRAY 0x8007
#define GLX_TRANSPARENT_RGB 0x8008
#define GLX_TRANSPARENT_INDEX 0x8009
#define GLX_VISUAL_ID 0x800B
#define GLX_SCREEN 0x800C
#define GLX_NON_CONFORMANT_CONFIG 0x800D
#define GLX_DRAWABLE_TYPE 0x8010
#define GLX_RENDER_TYPE 0x8011
#define GLX_X_RENDERABLE 0x8012
#define GLX_FBCONFIG_ID 0x8013
#define GLX_RGBA_TYPE 0x8014
#define GLX_COLOR_INDEX_TYPE 0x8015
#define GLX_MAX_PBUFFER_WIDTH 0x8016
#define GLX_MAX_PBUFFER_HEIGHT 0x8017
#define GLX_MAX_PBUFFER_PIXELS 0x8018
#define GLX_PRESERVED_CONTENTS 0x801B
#define GLX_LARGEST_PBUFFER 0x801C
#define GLX_WIDTH 0x801D
#define GLX_HEIGHT 0x801E
#define GLX_EVENT_MASK 0x801F
#define GLX_DAMAGED 0x8020
#define GLX_SAVED 0x8021
#define GLX_WINDOW 0x8022
#define GLX_PBUFFER 0x8023
#define GLX_PBUFFER_HEIGHT 0x8040
#define GLX_PBUFFER_WIDTH 0x8041
#define GLX_SAMPLE_BUFFERS 100000
#define GLX_SAMPLES 100001

/* GLX Commands */
extern GD_PUBLIC GLXFBConfig* glXChooseFBConfig(Display* dpy, int screen, const int* attrib_list, int* nelements);
extern GD_PUBLIC XVisualInfo* glXChooseVisual(Display* dpy, int screen, int* attribList);
extern GD_PUBLIC void glXCopyContext(Display* dpy, GLXContext src, GLXContext dst, unsigned long mask);
extern GD_PUBLIC GLXContext glXCreateContextAttribsARB(Display* dpy, GLXFBConfig config, GLXContext share_context, Bool direct, const int* attrib_list);
extern GD_PUBLIC GLXContext glXCreateContext(Display* dpy, XVisualInfo* vis, GLXContext shareList, Bool direct);
extern GD_PUBLIC GLXPixmap glXCreateGLXPixmap(Display* dpy, XVisualInfo* visual, Pixmap pixmap);
extern GD_PUBLIC GLXContext glXCreateNewContext(Display* dpy, GLXFBConfig config, int render_type, GLXContext share_list, Bool direct);
extern GD_PUBLIC GLXPbuffer glXCreatePbuffer(Display* dpy, GLXFBConfig config, const int* attrib_list);
extern GD_PUBLIC GLXPixmap glXCreatePixmap(Display* dpy, GLXFBConfig config, Pixmap pixmap, const int* attrib_list);
extern GD_PUBLIC GLXWindow glXCreateWindow(Display* dpy, GLXFBConfig config, Window win, const int* attrib_list);
extern GD_PUBLIC void glXDestroyContext(Display* dpy, GLXContext ctx);
extern GD_PUBLIC void glXDestroyGLXPixmap(Display* dpy, GLXPixmap pixmap);
extern GD_PUBLIC void glXDestroyPbuffer(Display* dpy, GLXPbuffer pbuf);
extern GD_PUBLIC void glXDestroyPixmap(Display* dpy, GLXPixmap pixmap);
extern GD_PUBLIC void glXDestroyWindow(Display* dpy, GLXWindow win);
extern GD_PUBLIC const char*  glXGetClientString(Display* dpy, int name);
extern GD_PUBLIC int glXGetConfig(Display* dpy, XVisualInfo* visual, int attrib, int* value);
extern GD_PUBLIC GLXContext glXGetCurrentContext(void);
extern GD_PUBLIC Display* glXGetCurrentDisplay(void);
extern GD_PUBLIC GLXDrawable glXGetCurrentDrawable(void);
extern GD_PUBLIC GLXDrawable glXGetCurrentReadDrawable(void);
extern GD_PUBLIC int glXGetFBConfigAttrib(Display* dpy, GLXFBConfig config, int attribute, int* value);
extern GD_PUBLIC GLXFBConfig* glXGetFBConfigs(Display* dpy, int screen, int* nelements);
extern GD_PUBLIC __GLXextFuncPtr glXGetProcAddress(const GLubyte* procName);
extern GD_PUBLIC void glXGetSelectedEvent(Display* dpy, GLXDrawable draw, unsigned long* event_mask);
extern GD_PUBLIC XVisualInfo* glXGetVisualFromFBConfig(Display* dpy, GLXFBConfig config);
extern GD_PUBLIC Bool glXIsDirect(Display* dpy, GLXContext ctx);
extern GD_PUBLIC Bool glXMakeContextCurrent(Display* dpy, GLXDrawable draw, GLXDrawable read, GLXContext ctx);
extern GD_PUBLIC Bool glXMakeCurrent(Display* dpy, GLXDrawable drawable, GLXContext ctx);
extern GD_PUBLIC int glXQueryContext(Display* dpy, GLXContext ctx, int attribute, int* value);
extern GD_PUBLIC void glXQueryDrawable(Display* dpy, GLXDrawable draw, int attribute, unsigned int* value);
extern GD_PUBLIC Bool glXQueryExtension(Display* dpy, int* errorb, int* event);
extern GD_PUBLIC const char*  glXQueryExtensionsString(Display* dpy, int screen);
extern GD_PUBLIC const char*  glXQueryServerString(Display* dpy, int screen, int name);
extern GD_PUBLIC Bool glXQueryVersion(Display* dpy, int* maj, int* min);
extern GD_PUBLIC void glXSelectEvent(Display* dpy, GLXDrawable draw, unsigned long event_mask);
extern GD_PUBLIC void glXSwapBuffers(Display* dpy, GLXDrawable drawable);
extern GD_PUBLIC void glXUseXFont(Font font, int first, int count, int list);
extern GD_PUBLIC void glXWaitGL(void);
extern GD_PUBLIC void glXWaitX(void);

#define GLX_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define GLX_CONTEXT_MINOR_VERSION_ARB 0x2092
#define GLX_CONTEXT_FLAGS_ARB 0x2094
#define GLX_CONTEXT_PROFILE_MASK_ARB 0x9126
#define GLX_CONTEXT_CORE_PROFILE_BIT_ARB 1
#define GLX_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB 2
GD_PUBLIC void glXSwapIntervalEXT(Display*,GLXDrawable,int);
GD_PUBLIC int glXSwapIntervalMESA(unsigned);
GD_PUBLIC int glXGetSwapIntervalMESA(void);
GD_PUBLIC int glXSwapIntervalSGI(int);
GD_PUBLIC int gd_glx_shutdown(void);
#endif
