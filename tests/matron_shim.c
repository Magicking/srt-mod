/* Host-test stand-in for the bits of matron srt-mod touches.
 * LD_PRELOAD this library so srt_mod.so finds screen_context_get_primary(),
 * and `require 'matron_shim'` it from Lua to draw and to make images. */
#include <cairo.h>
#include <lauxlib.h>
#include <lua.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static cairo_surface_t *screen_surface;
static cairo_t *screen_ctx;

static void ensure_screen(void) {
    if (!screen_surface) {
        screen_surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 128, 64);
        screen_ctx = cairo_create(screen_surface);
    }
}

const void *screen_context_get_primary(void) {
    ensure_screen();
    return screen_ctx;
}

typedef struct {
    void *surface;
    void *context;
    const void *previous_context;
    char *name;
} image_t;

static cairo_t *target(lua_State *l, int arg) {
    if (lua_gettop(l) >= arg && !lua_isnil(l, arg)) {
        image_t *i = (image_t *)luaL_checkudata(l, arg, "norns.image");
        return (cairo_t *)i->context;
    }
    ensure_screen();
    return screen_ctx;
}

/* rect(x, y, w, h, level 0..15 [, image]) */
static int l_rect(lua_State *l) {
    cairo_t *cr = target(l, 6);
    double v = luaL_checknumber(l, 5) / 15.0;
    cairo_set_source_rgb(cr, v, v, v);
    cairo_rectangle(cr, luaL_checknumber(l, 1), luaL_checknumber(l, 2),
                    luaL_checknumber(l, 3), luaL_checknumber(l, 4));
    cairo_fill(cr);
    cairo_surface_flush(cairo_get_target(cr));
    return 0;
}

/* pixel(x, y [, image]) -> 0..255 */
static int l_pixel(lua_State *l) {
    cairo_surface_t *s = cairo_get_target(target(l, 3));
    int x = (int)luaL_checkinteger(l, 1), y = (int)luaL_checkinteger(l, 2);
    unsigned char *d = cairo_image_surface_get_data(s);
    lua_pushinteger(l, d[y * cairo_image_surface_get_stride(s) + x * 4]);
    return 1;
}

/* peek() -> 128*64 levels (0..15), like _norns.screen_peek(0, 0, 128, 64) */
static int l_peek(lua_State *l) {
    ensure_screen();
    cairo_surface_flush(screen_surface);
    unsigned char *d = cairo_image_surface_get_data(screen_surface);
    int stride = cairo_image_surface_get_stride(screen_surface);
    char buf[128 * 64];
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 128; x++)
            buf[y * 128 + x] = (char)(((const unsigned int *)(d + y * stride))[x] & 0xF);
    lua_pushlstring(l, buf, sizeof buf);
    return 1;
}

static int l_now(lua_State *l) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    lua_pushnumber(l, ts.tv_sec + ts.tv_nsec / 1e9);
    return 1;
}

static int image_gc(lua_State *l) {
    image_t *i = (image_t *)luaL_checkudata(l, 1, "norns.image");
    if (i->context) cairo_destroy((cairo_t *)i->context);
    if (i->surface) cairo_surface_destroy((cairo_surface_t *)i->surface);
    i->context = i->surface = NULL;
    return 0;
}

/* create_image(w, h) */
static int l_create_image(lua_State *l) {
    int w = (int)luaL_checkinteger(l, 1), h = (int)luaL_checkinteger(l, 2);
    image_t *i = (image_t *)lua_newuserdata(l, sizeof(image_t));
    memset(i, 0, sizeof *i);
    i->surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    i->context = cairo_create((cairo_surface_t *)i->surface);
    if (luaL_newmetatable(l, "norns.image")) {
        lua_pushcfunction(l, image_gc);
        lua_setfield(l, -2, "__gc");
    }
    lua_setmetatable(l, -2);
    return 1;
}

/* sleep(seconds) */
static int l_sleep(lua_State *l) {
    double t = luaL_checknumber(l, 1);
    struct timespec ts = { (time_t)t, (long)((t - (time_t)t) * 1e9) };
    nanosleep(&ts, NULL);
    return 0;
}

/* dump(path [, image]): raw 8-bit luma (blue byte) of the surface */
static int l_dump(lua_State *l) {
    cairo_surface_t *s = cairo_get_target(target(l, 2));
    FILE *f = fopen(luaL_checkstring(l, 1), "wb");
    if (!f) return luaL_error(l, "cannot open %s", lua_tostring(l, 1));
    int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    unsigned char *d = cairo_image_surface_get_data(s);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            fputc(d[y * cairo_image_surface_get_stride(s) + x * 4], f);
    fclose(f);
    return 0;
}

static const luaL_Reg funcs[] = {
    {"sleep", l_sleep},
    {"dump", l_dump},
    {"rect", l_rect},
    {"pixel", l_pixel},
    {"peek", l_peek},
    {"now", l_now},
    {"create_image", l_create_image},
    {NULL, NULL},
};

int luaopen_matron_shim(lua_State *l) {
    luaL_newlib(l, funcs);
    return 1;
}
