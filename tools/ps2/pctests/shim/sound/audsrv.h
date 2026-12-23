#pragma once
struct audsrv_fmt_t { int freq, bits, channels; };
#define MAX_VOLUME 0x3fff
inline int audsrv_init() { return 0; } inline const char *audsrv_get_error_string() { return ""; } inline int audsrv_set_format(audsrv_fmt_t *) { return 0; } inline int audsrv_set_volume(int) { return 0; }
inline int audsrv_play_audio(const char *, int) { return 0; } inline int audsrv_on_fillbuf(int, int (*)(void *), void *) { return 0; } inline int audsrv_stop_audio() { return 0; } inline int audsrv_available() { return 0; } inline int audsrv_queued() { return 0; }
