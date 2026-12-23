/* Pictures between two logic steps.
 *
 * The game draws a frame with one call of 0x4fe520, after its logic step. While drawing (and partly before, during the
 * logic step) it writes every moving matrix into constant buffers through two functions:
 *   0x7aa620  thiscall (buffer, data, context)   camera (272 bytes), camera + shadows (496), object (112 = world matrix
 *                                                and the world matrix of the step before, both 3x4, plus one flag)
 *   0x7aa6d0  thiscall (buffer slot, context)    end of writing the bone matrices of a skinned object
 * For a picture between two steps the buffers get prev + (cur - prev) * alpha. The logic, its speed and the input stay
 * untouched, and nothing is guessed beyond the known state. record.c repeats the drawing commands. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <math.h>
#include <stdlib.h>
#include "loader.h"

typedef struct entry { DWORD key, nth, size, step, pass, count; void *res; int bones, drawn, hold; struct entry *next_out; float *prev, *cur; DWORD cap; float vel[3]; } entry;
#define TABLE 16384
static entry tab[TABLE]; static int used;
static entry *touched;                       /* written in this step */
static DWORD step = 1, pass = 1, main_thread; static int cut; static float alpha = 1;
static int active; static BYTE *trampoline;                     /* original start of 0x7aa620 */

static entry *find(DWORD key, DWORD nth)
{
    DWORD h = (key * 2654435761u ^ nth * 40503u) >> 7, i;
    for (i = 0; i < 64; i++) {
        entry *e = &tab[(h + i) % TABLE];
        if (e->key == key && e->nth == nth) return e;
        if (!e->key) { if (used > TABLE * 3 / 4) return NULL; used++; e->key = key; e->nth = nth; return e; }
    }
    return NULL;
}
static void clear_table(void) { int i; for (i = 0; i < TABLE; i++) free(tab[i].prev); memset(tab, 0, sizeof(tab)); used = 0; touched = NULL; }

/* stores the state of this step; the state of the step before becomes "prev" */
static void record(entry *e, const void *data, DWORD size)
{
    if (e->size != size) {
        if (e->cap < size) { free(e->prev); e->prev = malloc(size * 2); e->cap = e->prev ? size : 0; if (!e->prev) { e->size = 0; return; } }
        e->cur = (float *)((BYTE *)e->prev + size); memcpy(e->prev, data, size); e->size = size;
    } else if (e->step != step) memcpy(e->prev, step - e->step > 30 ? data : e->cur, size);
    memcpy(e->cur, data, size);
    if (e->step != step) { e->next_out = touched; touched = e; }
    e->step = step;
}

/* ---- which object is it? ----
 * Most objects keep their buffer, but some parts (the wheels of the other cars) are taken from a common pool in every
 * step, so the same buffer can belong to another car in the next step. The buffer's own last matrix is therefore only
 * used if it fits the movement; otherwise the matrix of the last step that leads to the new position is looked for. */
typedef struct { float m[12], vel[3]; } place;
static place places[2048]; static int nplaces;

static float similar(const float *a, const float *b)
{
    float d = 0, la = 0, lb = 0; int i;
    for (i = 0; i < 12; i++) if ((i & 3) != 3) { d += a[i] * b[i]; la += a[i] * a[i]; lb += b[i] * b[i]; }
    return d / (sqrtf(la * lb) + 1e-20f);
}
/* distance between the position expected from the last step and the new one */
static float off(const float *m, const float *vel, const float *now)
{
    float x = m[3] + vel[0] - now[3], y = m[7] + vel[1] - now[7], z = m[11] + vel[2] - now[11]; return sqrtf(x * x + y * y + z * z);
}
static void find_origin(entry *e, DWORD last)
{
    int i, own = last == step - 1, best = -1; float d = own ? off(e->prev, e->vel, e->cur) : 1e9f, bs = 1e9f;
    if (last != step && !(d < 0.15f)) {
        for (i = 0; i < nplaces; i++) { float s = off(places[i].m, places[i].vel, e->cur); if (s < 0.4f && s < bs) { s += 0.3f * (1 - similar(places[i].m, e->cur)); if (s < bs) { bs = s; best = i; } } }
        if (best >= 0 && bs + 0.15f < d) { memcpy(e->prev, places[best].m, 48); memcpy(e->prev + 12, e->cur + 12, 48); }
        else {
            entry *o; for (o = touched; o; o = o->next_out) if (o != e && o->size == 112 && !o->bones && !memcmp(o->cur, e->cur, 48) && memcmp(o->prev, o->cur, 48) && off(o->prev, o->vel, o->cur) < 0.4f) break;
            if (o) { memcpy(e->prev, o->prev, 48); memcpy(e->prev + 12, e->cur + 12, 48); }      /* another part of the same car */
            else if (!own) memcpy(e->prev, e->cur, e->size);      /* was not drawn in the last step and nothing fits */
        }
    }
    for (i = 0; i < 3; i++) e->vel[i] = e->cur[4 * i + 3] - e->prev[4 * i + 3];
}
/* places of all objects at the end of a step; parts of one car share theirs. The speed is compared as well: a part that
 * has just appeared has none yet and must not hide the others. */
static void keep_places(void)
{
    entry *e; int i; nplaces = 0;
    for (e = touched; e; e = e->next_out) if (e->size == 112 && !e->bones && nplaces < 2048) {
        if (e->vel[0] * e->vel[0] + e->vel[1] * e->vel[1] + e->vel[2] * e->vel[2] >= 36.f) continue;
        for (i = nplaces - 1; i >= 0 && i >= nplaces - 24; i--) if (!memcmp(places[i].m, e->cur, 48) && !memcmp(places[i].vel, e->vel, 12)) break;
        if (i >= 0 && i >= nplaces - 24) continue;
        memcpy(places[nplaces].m, e->cur, 48); memcpy(places[nplaces++].vel, e->vel, 12);
    }
}

static void mix(float *o, const float *a, const float *b, int n) { int i; for (i = 0; i < n; i++) o[i] = a[i] + (b[i] - a[i]) * alpha; }
/* 3x4 matrix, translation in the last column. Parts that turn far within one step (wheels) keep the new rotation. */
static void mix_matrix(float *o, const float *a, const float *b)
{
    float x = b[3] - a[3], y = b[7] - a[7], z = b[11] - a[11]; int i;
    if (!(x * x + y * y + z * z < 36.f)) { memcpy(o, b, 48); return; }           /* moved 6 m within a step: placed anew */
    mix(o, a, b, 12);
    if (!(similar(a, b) > 0.8f)) for (i = 0; i < 12; i++) if ((i & 3) != 3) o[i] = b[i];
}
static const void *blend(const entry *e)
{
    static float out[4096 / 4 * 4]; DWORD i;
    if (alpha >= 1 || cut || e->hold || e->size > sizeof(out)) return e->cur;
    if (e->size == 112) { mix_matrix(out, e->prev, e->cur); mix_matrix(out + 12, e->prev + 12, e->cur + 12); memcpy(out + 24, e->cur + 24, 16); }
    else if (e->bones) for (i = 0; i + 12 <= e->size / 4; i += 12) mix_matrix(out + i, e->prev + i, e->cur + i);
    else mix(out, e->prev, e->cur, e->size / 4);
    return out;
}

typedef BYTE(__thiscall *upload_fn)(BYTE *, const void *, void *);
static int tracked(DWORD size) { return size == 112 || size == 272 || size == 496; }

/* The cameras of the environment reflections show another side of the cube in every step. A camera that turns by more
 * than 25 degrees is such a side and is not blended, nor is the buffer (496 bytes) that belongs to it. */
static int hold;
static int turned(const float *a, const float *b)
{
    int r; for (r = 0; r < 68; r += 4) {
        float d = a[r] * b[r] + a[r + 1] * b[r + 1] + a[r + 2] * b[r + 2], l = (a[r] * a[r] + a[r + 1] * a[r + 1] + a[r + 2] * a[r + 2]) * (b[r] * b[r] + b[r + 1] * b[r + 1] + b[r + 2] * b[r + 2]);
        if (r != 32 && l > 1e-6f && d < 0.9f * sqrtf(l)) return 1;
    }
    return 0;
}

/* other threads go straight on, without a return address of this DLL on their stack: they may be waiting when a state is saved */
__attribute__((used)) static int __cdecl ours(const BYTE *buf) { return GetCurrentThreadId() == main_thread && tracked(*(DWORD *)(buf + 0x1c)); }
__attribute__((naked)) static void upload_hook(void) { __asm__("pushl %ecx\n\t pushl %ecx\n\t call _ours\n\t addl $4,%esp\n\t popl %ecx\n\t testl %eax,%eax\n\t jnz 1f\n\t jmp *_trampoline\n 1: jmp my_upload_"); }
static BYTE __fastcall my_upload(BYTE *buf, void *edx, const void *data, void *ctx) __asm__("my_upload_");
__attribute__((used)) static BYTE __fastcall my_upload(BYTE *buf, void *edx, const void *data, void *ctx)
{
    upload_fn real = (upload_fn)trampoline; DWORD size = *(DWORD *)(buf + 0x1c), nth, last; entry *e, *b; BYTE ok; (void)edx;
    if (GetCurrentThreadId() != main_thread || !tracked(size) || !(b = find((DWORD)buf, 0))) return real(buf, data, ctx);
    if (b->pass != pass) { b->pass = pass; b->count = 0; }
    nth = recording ? b->count++ : 0x8000; e = nth ? find((DWORD)buf, nth) : b;
    if (!e) return real(buf, data, ctx);
    last = e->step; record(e, data, size); e->bones = 0; if (size == 112) find_origin(e, last); e->res = *(void **)(buf + 0x34); e->drawn = recording;
    if (size == 272) hold = turned(e->prev, e->cur);
    e->hold = size != 112 && hold;
    record_bypass++; ok = real(buf, recording ? blend(e) : data, ctx); record_bypass--;
    record_tracked(e); return ok;
}

/* skinned object: +0x14 number of bones, +0x28 mapped matrices. "slot" is the constant buffer of this step (ring of 3). */
__attribute__((used)) void __cdecl bones_done(BYTE *obj, BYTE *slot)
{
    DWORD size = *(DWORD *)(obj + 0x14) * 48; void *map = *(void **)(obj + 0x28); entry *e;
    if (GetCurrentThreadId() != main_thread || !map || !size || size > 4096 * 4 || !(e = find((DWORD)obj, 0x9000))) return;
    record(e, map, size); e->bones = 1; e->res = *(void **)(*(BYTE **)(slot + 4) + 0x34); e->drawn = recording;
    if (recording) { memcpy(map, blend(e), size); record_mark(map, e); }
}
__attribute__((naked)) static void bones_hook(void)          /* call at 0x730911: ecx = slot, edi = object */
{
    __asm__("pushl %ecx\n\t pushl %ecx\n\t pushl %edi\n\t call *1f\n\t addl $8,%esp\n\t popl %ecx\n\t movl $0x7aa6d0,%eax\n\t jmp *%eax\n"
            "1: .long _bones_done");
}

/* A jump of the camera (new view, new scene) must not be blended. Camera object: position +0x74, target +0x80. */
static void check_cut(void)
{
    static float old[6]; float now[6], *c, v = 0, d = 0, la = 0, lb = 0; int i; void **o = ((void **(*)(void))0x57c910)();
    cut = 0; if (!o || !(c = ((float *(__thiscall *)(void *))(*(void ***)o)[1])(o))) return;
    memcpy(now, (BYTE *)c + 0x74, 12); memcpy(now + 3, (BYTE *)c + 0x80, 12);
    for (i = 0; i < 3; i++) { float p = old[i + 3] - old[i], q = now[i + 3] - now[i]; v += (now[i] - old[i]) * (now[i] - old[i]); d += p * q; la += p * p; lb += q * q; }
    cut = !(v < 36.f) || !(d > 0.9f * sqrtf(la * lb)); memcpy(old, now, 24);
}

void interp_write(void *entry_) { entry *e = entry_; void *r = e->res ? wrap_real(e->res) : NULL; if (r && e->size) record_write(r, blend(e), e->size); }
/* matrices written outside of the recorded part, i.e. during the logic step */
static void write_early(void) { entry *e; for (e = touched; e; e = e->next_out) if (!e->drawn) interp_write(e); }

/* start of drawing: all matrices of the logic step are known, camera included after the late update of the 3D layer */
void interp_begin(float a) { hold = 0;  main_thread = GetCurrentThreadId(); pass++; alpha = a; cut = 0; }
void interp_repeat(float a) { alpha = a; write_early(); }
/* leaves the exact state of the game in all buffers */
void interp_end_step(void) { entry *e; alpha = 1; for (e = touched; e; e = e->next_out) interp_write(e); keep_places(); touched = NULL; step++; pass++; if (used > TABLE * 3 / 4) clear_table(); }

/* 0x4fe710 draws the 3D layer: late update (camera, visibility, matrices of all objects), then 0x5232a0 draws the scene */
static void scene_layer(void)
{
    ((void (*)(void))0x5810e0)(); ((void (*)(void))0x524060)(); ((void (*)(void))0x51f130)(); ((void (*)(void))0x57f6b0)(); ((void (*)(void))0x569ec0)();
    if (active) { check_cut(); for (entry *e = touched; e; e = e->next_out) interp_write(e); }
    record_scene(1); ((void (*)(void))0x5232a0)(); record_scene(0);
}

void interp_init(void)
{
    DWORD rel; main_thread = GetCurrentThreadId();
    if (active) return;
    if (!trampoline) trampoline = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!trampoline) return;
    memcpy(trampoline, (void *)0x7aa620, 6); trampoline[6] = 0xE9; *(DWORD *)(trampoline + 7) = 0x7aa626 - (DWORD)(trampoline + 11);
    jump(0x7aa620, upload_hook); rel = (DWORD)bones_hook - 0x730911 - 5; patch(0x730911 + 1, &rel, 4); active = 1;
}
void interp_off(void) { if (active) { interp_reset(); patch(0x7aa620, trampoline, 6); patch(0x730911, "\xe8\xba\x9d\x07", 5); active = 0; } }
void scene_init(void) { jump(0x4fe710, scene_layer); }
/* after a load nothing of the last step is comparable */
void interp_reset(void) { if (active) { clear_table(); nplaces = 0; step++; pass++; } }
