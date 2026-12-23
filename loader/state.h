#ifndef D3_STATE_H
#define D3_STATE_H
#include <windows.h>
#include <d3d11.h>
/* Fixed addresses: whatever the memory of the game points to lies at the same place in every session. */
#define STACKS   0x40000000u      /* 1 MB for every thread */
#define MAXSLOT  96
#define PROXIES  0x46000000u      /* stand-ins for Direct3D and sound objects */
#define MAXPROXY 0x60000u
#define PROXY_CONTEXT (PROXIES + 32)
#define PROXY_SWAP (PROXIES + 64)
#define THUNKS   0x47000000u      /* method tables and jumps */
#define BIG_LO   0x80000000u      /* large blocks of the engine */
#define BIG_HI   0xE0000000u
#define ARENA    0xE0000000u

/* pack.c */
typedef struct { DWORD w[4]; } key128;
key128 hash128(const void *p, DWORD n, key128 seed);
int pack_open_write(HANDLE f); int pack_write(const void *p, DWORD n); int pack_close_write(void);
int pack_open_read(HANDLE f); int pack_read(void *p, DWORD n); void pack_close_read(void);
int store_open(void); int store_has(const key128 *k); int store_put(const key128 *k, const void *p, DWORD n); int store_flush(void); void store_reset(void); void *store_get(const key128 *k, DWORD *n);

/* growing buffer for the description of a state */
typedef struct { BYTE *p; DWORD n, cap, pos; int bad; } buf;
void b_put(buf *b, const void *p, DWORD n); void b_get(buf *b, void *p, DWORD n); void *b_ref(buf *b, DWORD n);
static inline void b_u32(buf *b, DWORD v) { b_put(b, &v, 4); }
static inline DWORD b_r32(buf *b) { DWORD v = 0; b_get(b, &v, 4); return v; }

/* wrap.c */
#include <stddef.h>
enum { K_FREE, K_DEVICE, K_CONTEXT, K_SWAP, K_DSOUND, K_BACK, K_BUFFER, K_TEX1, K_TEX2, K_TEX3, K_SRV, K_UAV, K_RTV, K_DSV, K_LAYOUT, K_VS, K_GS, K_PS, K_HS, K_DS, K_CS, K_BLEND, K_DEPTH, K_RASTER, K_SAMPLER, K_QUERY, K_PREDICATE, K_COUNTER, K_SBUF, K_COUNT };
void wrap_init(void); void *wrap_single(int kind, void *real); void *wrap_real(void *p); void wrap_frame(void);
int wrap_live(void); int wrap_save_list(buf *b); int wrap_save_settle(void); void wrap_save_keys(buf *b); int wrap_save_data(void); int wrap_load_check(buf *b, int resized); int wrap_load_list(buf *b); int wrap_load_data(void);
void wrap_free_list(void); void sound_hold(int on); void sound_forget(void);
extern void *present_stub;
#endif
