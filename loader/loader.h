#ifndef D3_LOADER_H
#define D3_LOADER_H
#include "shared.h"
extern struct d3cfg { int width, height, fullscreen, fps, fps_set /* 0 = like the display */, vsync, limiter, diag, vrr; } cfg;
extern d3_shared *shm;
void d3log(const char *fmt, ...);
int patch(DWORD va, const void *data, int n);
void jump(DWORD va, void *target);
void video_init(void); void video_apply(void); void screen_size(int *w, int *h, int *hz);
void scene_init(void); void record_shape(int w, int h); void record_scene(int on); void interp_init(void); void interp_off(void); void interp_begin(float alpha); void interp_repeat(float alpha); void interp_write(void *entry); void interp_end_step(void); void interp_reset(void);
struct ID3D11DeviceContext;
extern int recording, record_bypass;
int record_on(void); int video_resize(int w, int h); void menu_reset(void); extern HWND game_window; void record_init(struct ID3D11DeviceContext *c); void record_begin(void); void record_end(void); void record_play(void); unsigned long record_size(void);
void record_tracked(void *entry); void record_mark(void *mem, void *entry); void record_write(void *res, const void *data, unsigned long size);
/* state.c, wrap.c */
#define STATES 6          /* slot 0 is the quick slot */
#define THUMB_W 384
#define THUMB_H 216
void state_init(void); void state_fix_imports(void); void state_present(HRESULT (WINAPI *fn)(void *, UINT, UINT)); void state_pause(int on); int state_save(int n, const DWORD *thumb), state_load(int n), state_valid(int n);
const DWORD *state_thumb(int n); const SYSTEMTIME *state_time(int n); int state_ready(void); void state_size(int n, int *w, int *h); void state_graphics(int on); void record_free(int on);
void *wrap_single(int kind, void *real); void *wrap_real(void *p);
void sound_volume(int percent);
/* options.c */
enum { O_CHOICE, O_SLIDER, O_TOGGLE, O_ACTION, O_BIND };
typedef struct { const char *key, *label, *hint; int kind, lo, hi, step; } opt_row;
#define OPT_PAGES 4
extern const char *const opt_pages[OPT_PAGES];
void opt_init(void); const char *opt_get(const char *k); int opt_int(const char *k); const opt_row *opt_rows(int page, int i); void opt_text(const opt_row *r, char *o); void opt_step(const opt_row *r, int d, int wrap); void opt_reset_map(void); void opt_bind(const char *k, const char *src);
/* menu.c */
struct IDXGISwapChain; int menu_step(struct IDXGISwapChain *sc); int menu_toast(struct IDXGISwapChain *sc); void menu_present(struct IDXGISwapChain *sc);
#endif
