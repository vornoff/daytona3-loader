#ifndef D3_LOADER_H
#define D3_LOADER_H
#include "shared.h"
extern struct d3cfg { int width, height, fullscreen, fps, fps_set /* 0 = like the display */, vsync, limiter, diag, vrr, peak /* of the display in nits, 0 = ask DXGI */; } cfg;
extern d3_shared *shm;
void d3log(const char *fmt, ...);
int patch(DWORD va, const void *data, int n);
void jump(DWORD va, void *target);
void video_init(void); void video_apply(void); void screen_size(int *w, int *h, int *hz);
void scene_init(void); void record_shape(int w, int h); void record_scene(int on); void interp_init(void); void interp_off(void); void interp_begin(float alpha); void interp_repeat(float alpha); void interp_write(void *entry); void interp_end_step(void);
struct ID3D11DeviceContext;
extern int recording, record_bypass;
int record_on(void); void record_init(struct ID3D11DeviceContext *c); void record_begin(void); void record_end(void); void record_play(void); unsigned long record_size(void);
void record_tracked(void *entry); void record_mark(void *mem, void *entry); void record_write(void *res, const void *data, unsigned long size);
void record_free(int on);
/* pause.c */
void pause_init(void); void game_pause(int on); void sound_volume(int percent); void sound_frame(void);
/* champ.c */
extern struct champ { int race /* next race, 1 or 2 */, place[3], time[3], lap[3]; } champ;
int champ_step(void); void champ_resume(void); void champ_forget(void);
/* options.c */
enum { O_CHOICE, O_SLIDER, O_TOGGLE, O_ACTION, O_BIND };
typedef struct { const char *key, *label, *hint; int kind, lo, hi, step; } opt_row;
#define OPT_PAGES 4
extern const char *const opt_pages[OPT_PAGES];
void opt_init(void); const char *opt_get(const char *k); int opt_int(const char *k); const opt_row *opt_rows(int page, int i); void opt_text(const opt_row *r, char *o); void opt_step(const opt_row *r, int d, int wrap); void opt_reset_map(void); void opt_bind(const char *k, const char *src);
/* hdr.c */
struct IDXGIFactory; struct IDXGISwapChain; struct IUnknown; struct ID3D11Texture2D;
extern int hdr_on; void *hook_vt(void *obj, int slot, void *fn);
int hdr_wanted(struct IDXGIFactory *f, HWND w); int hdr_init(struct IUnknown *device, struct IDXGISwapChain *sc); void hdr_convert(struct IDXGISwapChain *sc); int hdr_peak(void); struct ID3D11Texture2D *hdr_screen(struct IDXGISwapChain *sc);
/* menu.c */
int menu_step(struct IDXGISwapChain *sc); void menu_present(struct IDXGISwapChain *sc);
#endif
