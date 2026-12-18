#ifndef __SRT_MOD_NORNS_COMPAT_H__
#define __SRT_MOD_NORNS_COMPAT_H__

// The few private matron details srt-mod relies on, declared locally so the
// module builds without a norns source tree, and resolved at runtime so one
// binary loads into both the classic C matron and the converged C++ `norns`
// binary (where matron symbols are C++-mangled).

extern "C" {
#include <cairo.h>
#include <lauxlib.h>
#include <lua.h>
}

#include <dlfcn.h>

// matron/src/lua_eval.h
#ifndef lua_check_num_args
#define SRT_MOD_STRING_NUM(n) #n
#define lua_check_num_args(n)                                                  \
    if (lua_gettop(l) != n) {                                                  \
        return luaL_error(l, "error: requires " SRT_MOD_STRING_NUM(n) " arguments"); \
    }
#endif

// matron/src/weaver.c(c): userdata behind screen.create_image()
typedef struct {
    void *surface;                  // screen_surface_t* == cairo_surface_t*
    void *context;                  // screen_context_t*
    const void *previous_context;
    char *name;
} _image_t;

static const char *_image_class_name = "norns.image";

static inline _image_t *_image_check(lua_State *l, int arg) {
    void *ud = luaL_checkudata(l, arg, _image_class_name);
    luaL_argcheck(l, ud != NULL, arg, "image object expected");
    return (_image_t *)ud;
}

// matron/src/hardware/screen.h: const screen_context_t *screen_context_get_primary(void)
// (screen_context_t is a cairo_t in matron's cairo backend)
static inline cairo_t *primary_screen_context() {
    typedef const void *(*fn_t)(void);
    static fn_t fn = NULL;
    if (fn == NULL) {
        const char *names[] = {
            "screen_context_get_primary",       // C matron
            "_Z26screen_context_get_primaryv",  // C++ (converged) norns
        };
        for (const char *name : names) {
            fn = (fn_t)dlsym(RTLD_DEFAULT, name);
            if (fn) break;
        }
    }
    return fn ? (cairo_t *)fn() : NULL;
}

#endif
