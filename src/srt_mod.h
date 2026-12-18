#ifndef __SRT_MOD_H__
#define __SRT_MOD_H__

#define SRT_MOD_VERSION "0.1.0"

#ifndef SRT_MOD_API
#define SRT_MOD_API __attribute__ ((visibility ("default")))
#endif

extern "C" {
#include <lua.h>

SRT_MOD_API int luaopen_srt_mod(lua_State *L);
} // extern "C"

#include <atomic>

class StreamSender;

// true while streams are being updated (shared with the JACK callback)
extern std::atomic<bool> srt_mod_running;

// the sender for the norns screen, or null before init()
StreamSender* srt_mod_screen_sender();

#endif
