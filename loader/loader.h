#ifndef D3_LOADER_H
#define D3_LOADER_H
#include "shared.h"
extern struct d3cfg { int width, height, fullscreen, fps, vsync, limiter, diag, vrr; } cfg;
extern d3_shared *shm;
void d3log(const char *fmt, ...);
int patch(DWORD va, const void *data, int n);
void jump(DWORD va, void *target);
void video_init(void);
void scene_init(void); void record_shape(int w, int h); void record_scene(int on); void interp_init(void); void interp_begin(float alpha); void interp_repeat(float alpha); void interp_write(void *entry); void interp_end_step(void); void interp_reset(void);
struct ID3D11DeviceContext;
extern int recording, record_bypass;
void record_init(struct ID3D11DeviceContext *c); void record_begin(void); void record_end(void); void record_play(void); unsigned long record_size(void);
void record_tracked(void *entry); void record_mark(void *mem, void *entry); void record_write(void *res, const void *data, unsigned long size);
/* state.c */
#define STATES 6          /* slot 0 is the quick slot */
struct ID3D11Device; void state_init(void); void state_device(struct ID3D11Device *d, struct ID3D11DeviceContext *c); void state_frame(void); void state_pause(int on);
int state_save(int n), state_load(int n), state_valid(int n); void state_drop(int n);
int state_ready(void); void state_own(int on); void state_graphics(int on); void record_free(int on);
/* menu.c */
struct IDXGISwapChain; int menu_step(struct IDXGISwapChain *sc); int menu_toast(struct IDXGISwapChain *sc); void menu_present(struct IDXGISwapChain *sc);
#endif
