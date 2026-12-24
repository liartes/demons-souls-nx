/* dk_ps_memo.c -- see dk_ps_memo.h. The drawing thread's, after the start's screen's (which is done before the game). */
#include "dk_ps_memo.h"
#include "dk_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void _start(void);

typedef struct { uint64_t id, dksh, full; } One;
#define SLOTS 8192u                 /* (a power of two; three quarters full at most) */
static One *s_t;                    /* id 0: free */
static unsigned s_n;
static uint64_t s_tag;              /* 0: off */
static int s_ready;

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 1099511628211ull;
    return h;
}
static One *slot(uint64_t id)
{
    unsigned i = (unsigned)(id ^ id >> 31) & (SLOTS - 1);
    while (s_t[i].id && s_t[i].id != id) i = (i + 1) & (SLOTS - 1);
    return &s_t[i];
}
static void put(const One *o)
{
    if (!o->id || s_n >= SLOTS / 4 * 3) return;
    One *const s = slot(o->id);
    if (!s->id) s_n++;
    *s = *o;
}
static void list_name(char out[24]) { snprintf(out, 24, "known.%016llx", (unsigned long long)s_tag); }
static void one_name(char out[24], uint64_t id)
{
    snprintf(out, 24, "%016llx.%06x", (unsigned long long)id, (unsigned)(s_tag >> 40));
}

void dkm_open(uint64_t settings)
{
    static int opened;
    if (opened++) return;
    const char *e = getenv("DESNX_DK_PS_MEMO");
    if (e && *e == '0') return;
    /* The NRO's header is the start of its first page: the linker's build id, a hash of the whole program, is at 0x40. */
    const uint8_t *const nro = (const uint8_t *)(uintptr_t)&_start;
    uint64_t any = 0;
    for (int i = 0; i < 16; i++) any |= nro[0x40 + i];
    if (memcmp(nro + 0x10, "NRO0", 4) || !any) { printf("[dk] no build id: each pixel program's text is made at its first draw\n"); return; }
    if (!(s_t = (One *)calloc(SLOTS, sizeof *s_t))) return;
    s_tag = fnv(fnv(14695981039346656037ull, nro + 0x40, 20), &settings, sizeof settings);
    if (!s_tag) s_tag = 1;
    char name[24], end[8];
    void *p;
    size_t n;
    list_name(name);
    if (dks_read(name, &p, &n)) {
        for (size_t i = 0; i + 1 <= n / sizeof(One); i++) { One o; memcpy(&o, (const uint8_t *)p + i * sizeof o, sizeof o); put(&o); }
        free(p);
        s_ready = 1;
    }
    const char *nm;
    snprintf(end, sizeof end, ".%06x", (unsigned)(s_tag >> 40));
    for (unsigned i = 0; dks_at(i, &nm); i++) {
        if (strlen(nm) != 23 || strcmp(nm + 16, end) || !dks_read(nm, &p, &n)) continue;
        One o;
        if (n == sizeof o) { memcpy(&o, p, sizeof o); put(&o); }
        free(p);
    }
    printf("[dk] pixel programs known without their text: %u\n", s_n);
}
int dkm_ready(void) { return !s_tag || s_ready; }
unsigned dkm_count(void) { return s_n; }
int dkm_find(uint64_t id, uint64_t *dksh, uint64_t *full)
{
    if (!s_tag || !id) return 0;
    const One *const s = slot(id);
    if (!s->id) return 0;
    *dksh = s->dksh;
    *full = s->full;
    return 1;
}
void dkm_add(uint64_t id, uint64_t dksh, uint64_t full, int keep)
{
    if (!s_tag || !id || !dksh) return;
    const One o = {id, dksh, full};
    const One *const s = slot(id);
    if (s->id && !memcmp(s, &o, sizeof o)) return;
    put(&o);
    if (!keep) return;
    char name[24];
    one_name(name, id);
    dks_add(name, &o, sizeof o);
}
void dkm_save(void)
{
    if (!s_tag || !s_n) return;
    One *const all = (One *)malloc(s_n * sizeof *all);
    if (!all) return;
    unsigned n = 0;
    for (unsigned i = 0; i < SLOTS && n < s_n; i++) if (s_t[i].id) all[n++] = s_t[i];
    char name[24];
    list_name(name);
    dks_add(name, all, n * sizeof *all);
    free(all);
    s_ready = 1;
}
