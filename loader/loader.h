#ifndef D3_LOADER_H
#define D3_LOADER_H
#include "shared.h"
extern struct d3cfg { int width, height, fullscreen, fps, vsync, limiter, diag, vrr; } cfg;
extern d3_shared *shm;
void d3log(const char *fmt, ...);
int patch(DWORD va, const void *data, int n);
void jump(DWORD va, void *target);
void video_init(void);
void scene_init(void); void record_shape(int w, int h); void record_scene(int on); void interp_init(void); void interp_begin(float alpha); void interp_repeat(float alpha); void interp_write(void *entry); void interp_end_step(void);
struct ID3D11DeviceContext;
extern int recording, record_bypass;
void record_init(struct ID3D11DeviceContext *c); void record_begin(void); void record_end(void); void record_play(void); unsigned long record_size(void);
void record_tracked(void *entry); void record_mark(void *mem, void *entry); void record_write(void *res, const void *data, unsigned long size);
#endif
