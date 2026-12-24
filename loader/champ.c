/* Progress of a championship: three races, the first three places qualify for the next one. The arcade game forgets it
 * when a race is lost or the game ends; here it is kept and offered when Championship is chosen again.
 *
 * The game manager (pointer at 0x1628c78) holds all of it: +0x07 place of the last race (0 = first), +0x09 goal reached,
 * +0x0a championship, +0x0b race (0 to 2; the game derives the track from it when the race is loaded), +0x0c place,
 * +0x10 total time and +0x1c best lap of each race (1/64 s). The times are written with the result, before the race number
 * goes up. +0x29 is set for tournaments. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include "loader.h"

#define CHAMP_FILE "..\\ShellData\\d3champ.ini"      /* linked to the saves of the launcher */
#define MANAGER (*(unsigned char **)0x1628c78)
struct champ champ;

static int value(const char *k, int i) { char n[16]; wsprintfA(n, "%s%d", k, i + 1); return GetPrivateProfileIntA("Championship", n, -1, CHAMP_FILE); }
static int load(void)
{
    int i; memset(&champ, 0, sizeof(champ)); champ.race = GetPrivateProfileIntA("Championship", "Race", 0, CHAMP_FILE) - 1;
    if (champ.race < 1 || champ.race > 2) return 0;
    for (i = 0; i < champ.race; i++) {
        champ.place[i] = value("Place", i) - 1; champ.time[i] = value("Time", i); champ.lap[i] = value("Lap", i);
        if (champ.place[i] < 0 || champ.place[i] > 2 || champ.time[i] <= 0 || champ.lap[i] < 0) { d3log("championship: damaged file ignored"); return 0; }
    }
    return 1;
}
static void store(const unsigned char *g, int race)      /* race: the next one */
{
    char s[256]; int i, n; DWORD w; HANDLE f; n = wsprintfA(s, "[Championship]\r\nRace=%d\r\n", race + 1);
    for (i = 0; i < race; i++) n += wsprintfA(s + n, "Place%d=%d\r\nTime%d=%d\r\nLap%d=%d\r\n", i + 1, g[0x0c + i] + 1, i + 1, ((const int *)(g + 0x10))[i], i + 1, ((const int *)(g + 0x1c))[i]);
    f = CreateFileA(CHAMP_FILE ".new", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL); i = f != INVALID_HANDLE_VALUE && WriteFile(f, s, n, &w, NULL) && w == (DWORD)n;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (i && MoveFileExA(CHAMP_FILE ".new", CHAMP_FILE, MOVEFILE_REPLACE_EXISTING)) d3log("championship: saved, next race %d", race + 1); else d3log("championship: cannot be saved (%lu)", GetLastError());
}
void champ_forget(void) { if (DeleteFileA(CHAMP_FILE)) d3log("championship: progress removed"); }
void champ_resume(void)
{
    unsigned char *g = MANAGER; int i; if (!g) return;
    for (i = 0; i < champ.race; i++) { g[0x0c + i] = champ.place[i]; ((int *)(g + 0x10))[i] = champ.time[i]; ((int *)(g + 0x1c))[i] = champ.lap[i]; }
    g[0x0b] = champ.race; d3log("championship: goes on with race %d", champ.race + 1);
}
/* called once per logic step; 1: Championship has just been chosen and there is progress to go on with */
int champ_step(void)
{
    static int on, done, last; const unsigned char *g = MANAGER; int r, t;
    if (!g || !g[0x0a] || g[0x29]) { on = 0; return 0; }
    r = g[0x0b];
    if (!on) { on = 1; done = -1; return r == 0 && !((const int *)(g + 0x10))[0] && load(); }
    /* after "CONTINUE?" the same race runs again and replaces its result: a new time is stored once more */
    if (r > 2 || !g[0x09] || (r < 2 && g[0x07] > 2) || !(t = ((const int *)(g + 0x10))[r]) || (r == done && t == last)) return 0;
    done = r; last = t; if (r == 2) champ_forget(); else store(g, r + 1);
    return 0;
}
