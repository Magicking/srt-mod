#include "srt_mod.h"
#include "srt_mod_audio.h"
#include "stream_sender.h"

#include <srt/srt.h>
#include <sys/syslog.h>

#include <cstdio>
#include <iostream>
#include <map>
#include <memory>
#include <string>

#include "norns_compat.h"

#define MSG(contents) \
    std::cerr << "srt-mod: " << contents << "\n"

std::atomic<bool> srt_mod_running{false};

namespace {

struct Entry {
    cairo_surface_t* surface;
    std::unique_ptr<StreamSender> sender;

    Entry(cairo_surface_t* s, StreamSender* snd) : surface(s), sender(snd) {
        cairo_surface_reference(surface);
    }
    ~Entry() {
        sender.reset(); // join the worker before releasing the surface
        cairo_surface_destroy(surface);
    }
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
};

// Held on the heap and never destroyed by static destructors: at process
// exit their order relative to libsrt's globals is unspecified. Teardown
// happens in full_cleanup(), from cleanup() or the Lua finalizer below.
std::map<cairo_surface_t*, std::unique_ptr<Entry>>& senders =
    *new std::map<cairo_surface_t*, std::unique_ptr<Entry>>();
cairo_surface_t* screen_surface = NULL;
StreamConfig config;            // applies to the screen sender
bool initialized = false;
bool srt_started = false;

int next_image_port() {
    int port = config.port + 1;
    bool taken = true;
    while (taken) {
        taken = false;
        for (auto& kv : senders) {
            if (kv.second->sender->config().port == port) {
                taken = true;
                port++;
                break;
            }
        }
    }
    return port;
}

bool create_sender(cairo_surface_t* surface, const char* name, const StreamConfig& cfg) {
    if (senders.find(surface) != senders.end()) {
        MSG("a sender already exists for this surface");
        return false;
    }
    StreamSender* sender = new StreamSender(name, cfg);
    if (!sender->ok()) {
        delete sender;
        return false;
    }
    senders.emplace(surface, std::unique_ptr<Entry>(new Entry(surface, sender)));
    return true;
}

void destroy_sender(cairo_surface_t* surface) {
    auto it = senders.find(surface);
    if (it == senders.end()) {
        MSG("no sender exists for this surface");
        return;
    }
    if (surface == screen_surface) {
        // the screen sender may own the audio source's consumer side
        StreamSender* s = it->second->sender.get();
        s->set_audio(NULL);
        screen_surface = NULL;
    }
    senders.erase(it);
}

void create_screen_sender() {
    cairo_t* ctx = primary_screen_context();
    if (ctx == NULL) {
        MSG("no primary screen context (screen_context_get_primary not found)");
        return;
    }
    cairo_surface_t* surface = cairo_get_target(ctx);
    if (create_sender(surface, "screen", config)) {
        screen_surface = surface;
        reattach_jack_audio();
    }
}

// 8-bit luma from a cairo image surface. norns draws in gray, so on the
// screen all colour channels are equal and this is an exact copy; colour
// images get BT.601 luma of their premultiplied (black-composited) colour.
void send_surface(cairo_surface_t* surface, StreamSender* sender) {
    if (cairo_surface_get_type(surface) != CAIRO_SURFACE_TYPE_IMAGE ||
        cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        return;
    }
    cairo_format_t format = cairo_image_surface_get_format(surface);
    if (format != CAIRO_FORMAT_ARGB32 && format != CAIRO_FORMAT_RGB24) {
        return;
    }
    cairo_surface_flush(surface);
    const unsigned char* data = cairo_image_surface_get_data(surface);
    if (data == NULL) return;
    int w = cairo_image_surface_get_width(surface);
    int h = cairo_image_surface_get_height(surface);
    int stride = cairo_image_surface_get_stride(surface);

    uint8_t* out = sender->begin_frame(w, h);
    if (!out) return;
    for (int y = 0; y < h; y++) {
        const uint32_t* row = (const uint32_t*)(data + (size_t)y * stride);
        uint8_t* o = out + (size_t)y * w;
        for (int x = 0; x < w; x++) {
            uint32_t p = row[x];
            uint32_t r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
            o[x] = (uint8_t)((r * 77 + g * 150 + b * 29 + 128) >> 8);
        }
    }
    sender->commit_frame();
}

StreamSender* sender_for_arg(lua_State* l, int arg) {
    if (lua_gettop(l) >= arg && !lua_isnil(l, arg)) {
        _image_t* i = _image_check(l, arg);
        auto it = senders.find((cairo_surface_t*)i->surface);
        return it == senders.end() ? NULL : it->second->sender.get();
    }
    return srt_mod_screen_sender();
}

void push_config(lua_State* l, const StreamConfig& c) {
    lua_newtable(l);
    lua_pushinteger(l, c.port); lua_setfield(l, -2, "port");
    lua_pushstring(l, c.host.c_str()); lua_setfield(l, -2, "host");
    lua_pushstring(l, c.host.empty() ? "listener" : "caller"); lua_setfield(l, -2, "mode");
    lua_pushinteger(l, c.latency_ms); lua_setfield(l, -2, "latency_ms");
    lua_pushinteger(l, c.scale); lua_setfield(l, -2, "scale");
    lua_pushnumber(l, c.gop_seconds); lua_setfield(l, -2, "gop_seconds");
    lua_pushinteger(l, c.fps_divisor); lua_setfield(l, -2, "fps_divisor");
    lua_pushinteger(l, c.audio_bits); lua_setfield(l, -2, "audio_bits");
    lua_pushinteger(l, c.max_clients); lua_setfield(l, -2, "max_clients");
    lua_pushstring(l, c.bind.c_str()); lua_setfield(l, -2, "bind");
    lua_pushstring(l, c.streamid.c_str()); lua_setfield(l, -2, "streamid");
}

// Parsing never raises a Lua error itself (luaL_error longjmps, which would
// skip C++ destructors); it reports the problem in `err` instead.
bool int_field(lua_State* l, int idx, const char* key, int& v, int lo, int hi, char* err, size_t n) {
    lua_getfield(l, idx, key);
    bool ok = true;
    if (!lua_isnil(l, -1)) {
        int isnum = 0;
        lua_Integer x = lua_tointegerx(l, -1, &isnum);
        if (!isnum || x < lo || x > hi) {
            snprintf(err, n, "configure: %s must be an integer in %d..%d", key, lo, hi);
            ok = false;
        } else {
            v = (int)x;
        }
    }
    lua_pop(l, 1);
    return ok;
}

bool string_field(lua_State* l, int idx, const char* key, std::string& v, char* err, size_t n) {
    lua_getfield(l, idx, key);
    bool ok = true;
    if (!lua_isnil(l, -1)) {
        if (lua_type(l, -1) != LUA_TSTRING) {
            snprintf(err, n, "configure: %s must be a string", key);
            ok = false;
        } else {
            v = lua_tostring(l, -1);
        }
    }
    lua_pop(l, 1);
    return ok;
}

bool parse_config(lua_State* l, StreamConfig& c, char* err, size_t n) {
    if (!int_field(l, 1, "port", c.port, 1, 65535, err, n)) return false;
    if (!int_field(l, 1, "latency_ms", c.latency_ms, 20, 8000, err, n)) return false;
    if (!int_field(l, 1, "scale", c.scale, 1, 8, err, n)) return false;
    if (!int_field(l, 1, "fps_divisor", c.fps_divisor, 1, 60, err, n)) return false;
    if (!int_field(l, 1, "audio_bits", c.audio_bits, 16, 24, err, n)) return false;
    if (c.audio_bits != 16 && c.audio_bits != 24) {
        snprintf(err, n, "configure: audio_bits must be 16 or 24");
        return false;
    }
    if (!int_field(l, 1, "max_clients", c.max_clients, 1, 16, err, n)) return false;

    lua_getfield(l, 1, "gop_seconds");
    if (!lua_isnil(l, -1)) {
        int isnum = 0;
        double g = lua_tonumberx(l, -1, &isnum);
        if (!isnum || g < 0.1 || g > 60) {
            lua_pop(l, 1);
            snprintf(err, n, "configure: gop_seconds must be a number in 0.1..60");
            return false;
        }
        c.gop_seconds = g;
    }
    lua_pop(l, 1);

    std::string mode;
    if (!string_field(l, 1, "bind", c.bind, err, n)) return false;
    if (!string_field(l, 1, "mode", mode, err, n)) return false;
    if (!string_field(l, 1, "host", c.host, err, n)) return false;
    if (!string_field(l, 1, "streamid", c.streamid, err, n)) return false;
    if (c.streamid.size() > 512) {
        snprintf(err, n, "configure: streamid is limited to 512 bytes");
        return false;
    }
    if (mode == "listener") {
        c.host.clear();
    } else if (mode == "caller") {
        if (c.host.empty()) {
            snprintf(err, n, "configure: caller mode needs a host");
            return false;
        }
    } else if (!mode.empty()) {
        snprintf(err, n, "configure: mode must be \"listener\" or \"caller\"");
        return false;
    }
    return true;
}

} // namespace

StreamSender* srt_mod_screen_sender() {
    if (!screen_surface) return NULL;
    auto it = senders.find(screen_surface);
    return it == senders.end() ? NULL : it->second->sender.get();
}

//
// lua methods
//

static int srt_mod_init(lua_State *l) {
    lua_check_num_args(0);
    if (initialized) return 0;
    if (!srt_started) {
        if (srt_startup() < 0) {
            MSG("srt_startup failed");
            return 0;
        }
        srt_setloglevel(LOG_CRIT);
        srt_started = true;
    }
    initialized = true;
    create_screen_sender();
    MSG("initialized (version " SRT_MOD_VERSION ", libsrt " SRT_VERSION_STRING ")");
    return 0;
}

static void full_cleanup() {
    srt_mod_running = false;
    cleanup_jack();
    senders.clear();
    screen_surface = NULL;
    if (srt_started) {
        srt_cleanup();
        srt_started = false;
    }
    if (initialized) {
        initialized = false;
        MSG("stopped");
    }
}

static int srt_mod_cleanup(lua_State *l) {
    lua_check_num_args(0);
    full_cleanup();
    return 0;
}

// Finalizer of a sentinel userdata: when the Lua state closes without
// cleanup() having been called, stop threads and sockets before Lua
// dlclose()s this library underneath them.
static int srt_mod_gc(lua_State *l) {
    (void)l;
    full_cleanup();
    return 0;
}

static int srt_mod_configure(lua_State *l) {
    lua_check_num_args(1);
    luaL_checktype(l, 1, LUA_TTABLE);
    char err[160] = "";
    bool ok;
    {
        StreamConfig c = config;
        ok = parse_config(l, c, err, sizeof err);
        if (ok) {
            config = c;
            if (initialized) {
                // apply now: recreate the screen sender (clients reconnect)
                if (screen_surface) destroy_sender(screen_surface);
                create_screen_sender();
            }
        }
    }
    if (!ok) return luaL_error(l, "%s", err);
    return 0;
}

static int srt_mod_get_config(lua_State *l) {
    lua_check_num_args(0);
    push_config(l, config);
    return 1;
}

// norns draws on its own screen thread, so reading the primary surface from
// Lua can catch a frame half drawn. mod.lua therefore passes the result of
// _norns.screen_peek(0, 0, 128, 64): one level (0-15) per pixel, read on the
// screen thread after all queued drawing.
static void send_levels(const unsigned char* levels, StreamSender* sender) {
    uint8_t* out = sender->begin_frame(128, 64);
    if (!out) return;
    for (int i = 0; i < 128 * 64; i++) out[i] = (uint8_t)((levels[i] & 0xF) * 17);
    sender->commit_frame();
}

static int srt_mod_update(lua_State *l) {
    if (lua_gettop(l) > 1) return luaL_error(l, "wrong number of arguments");
    // update()        : read every surface directly (scripts, tests)
    // update(levels)  : screen from screen_peek levels, images directly
    // update(false)   : images only, leave the screen stream as it is
    size_t len = 0;
    const char* levels = NULL;
    bool skip_screen = false;
    if (lua_gettop(l) == 1 && lua_isboolean(l, 1)) skip_screen = !lua_toboolean(l, 1);
    else if (lua_gettop(l) == 1 && !lua_isnil(l, 1)) levels = luaL_checklstring(l, 1, &len);
    if (!initialized || !srt_mod_running) return 0;
    for (auto& kv : senders) {
        if (kv.first == screen_surface && skip_screen) continue;
        if (levels && kv.first == screen_surface) {
            if (len == 128 * 64) send_levels((const unsigned char*)levels, kv.second->sender.get());
        } else {
            send_surface(kv.first, kv.second->sender.get());
        }
    }
    return 0;
}

static int srt_mod_start(lua_State *l) {
    lua_check_num_args(0);
    srt_mod_running = true;
    return 0;
}

static int srt_mod_stop(lua_State *l) {
    lua_check_num_args(0);
    srt_mod_running = false;
    return 0;
}

static int srt_mod_is_running(lua_State *l) {
    lua_check_num_args(0);
    lua_pushboolean(l, srt_mod_running.load());
    return 1;
}

static int srt_mod_init_audio(lua_State *l) {
    int nargs = lua_gettop(l);
    if (nargs >= 1 && lua_istable(l, 1)) {
        int n = (int)lua_rawlen(l, 1);
        if (n <= 0 || n > 8) {
            return luaL_error(l, "init_audio: table must contain 1..8 port names");
        }
        const char* ports[8];
        for (int i = 0; i < n; i++) {
            lua_rawgeti(l, 1, i + 1);
            if (!lua_isstring(l, -1)) {
                return luaL_error(l, "init_audio: all table elements must be strings");
            }
            ports[i] = lua_tostring(l, -1); // stays valid: the table holds it
            lua_pop(l, 1);
        }
        initialize_jack(ports, n);
    } else {
        const char* ports[2] = { "crone:output_1", "crone:output_2" };
        if (nargs >= 1 && lua_isstring(l, 1)) ports[0] = lua_tostring(l, 1);
        if (nargs >= 2 && lua_isstring(l, 2)) ports[1] = lua_tostring(l, 2);
        initialize_jack(ports, 2);
    }
    return 0;
}

static int srt_mod_cleanup_audio(lua_State *l) {
    lua_check_num_args(0);
    cleanup_jack();
    return 0;
}

static int srt_mod_create_image_sender(lua_State *l) {
    int nargs = lua_gettop(l);
    if (nargs < 2 || nargs > 3) {
        return luaL_error(l, "create_image_sender(image, name [, port])");
    }
    _image_t *i = _image_check(l, 1);
    const char *name = luaL_checkstring(l, 2);
    int port = nargs == 3 ? (int)luaL_checkinteger(l, 3) : 0;
    if (!initialized) {
        return luaL_error(l, "srt-mod is not initialized");
    }
    bool ok = false;
    {
        StreamConfig c = config;
        c.host.clear(); // image senders always listen
        c.streamid.clear();
        c.port = port > 0 ? port : next_image_port();
        port = c.port;
        ok = i->surface != NULL && create_sender((cairo_surface_t*)i->surface, name, c);
    }
    if (ok) {
        lua_pushinteger(l, port);
    } else {
        lua_pushnil(l);
    }
    return 1;
}

static int srt_mod_destroy_image_sender(lua_State *l) {
    lua_check_num_args(1);
    if (lua_isnil(l, 1)) return 0;
    _image_t *i = _image_check(l, 1);
    if (i->surface != NULL && (cairo_surface_t*)i->surface != screen_surface) {
        destroy_sender((cairo_surface_t*)i->surface);
    }
    return 0;
}

static int srt_mod_clients(lua_State *l) {
    StreamSender* s = sender_for_arg(l, 1);
    lua_pushinteger(l, s ? s->clients() : 0);
    return 1;
}

static int srt_mod_url(lua_State *l) {
    StreamSender* s = sender_for_arg(l, 1);
    if (!s) {
        lua_pushnil(l);
    } else {
        lua_pushstring(l, s->url().c_str());
    }
    return 1;
}

static int srt_mod_audio_active(lua_State *l) {
    lua_check_num_args(0);
    lua_pushboolean(l, jack_audio_active());
    return 1;
}

static int srt_mod_version(lua_State *l) {
    lua_check_num_args(0);
    lua_pushstring(l, SRT_MOD_VERSION);
    return 1;
}

static const luaL_Reg funcs[] = {
    {"init", srt_mod_init},
    {"cleanup", srt_mod_cleanup},
    {"configure", srt_mod_configure},
    {"config", srt_mod_get_config},
    {"init_audio", srt_mod_init_audio},
    {"cleanup_audio", srt_mod_cleanup_audio},
    {"audio_active", srt_mod_audio_active},
    {"update", srt_mod_update},
    {"start", srt_mod_start},
    {"stop", srt_mod_stop},
    {"is_running", srt_mod_is_running},
    {"create_image_sender", srt_mod_create_image_sender},
    {"destroy_image_sender", srt_mod_destroy_image_sender},
    {"clients", srt_mod_clients},
    {"url", srt_mod_url},
    {"version", srt_mod_version},
    {NULL, NULL}
};

SRT_MOD_API int luaopen_srt_mod(lua_State *L) {
    // the sentinel is created after the package library's loaded-C-libs
    // table, so Lua runs its finalizer before unloading this module
    lua_newuserdata(L, 1);
    lua_newtable(L);
    lua_pushcfunction(L, srt_mod_gc);
    lua_setfield(L, -2, "__gc");
    lua_setmetatable(L, -2);
    lua_setfield(L, LUA_REGISTRYINDEX, "srt_mod.sentinel");

    lua_newtable(L);
    luaL_setfuncs(L, funcs, 0);
    lua_pushstring(L, SRT_MOD_VERSION);
    lua_setfield(L, -2, "VERSION");
    return 1;
}
