/* dk_shader_list.c -- see dk_shader_list.h. */
#include "dk_shader_list.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__asm__(".section .rodata.shader_list,\"a\"\n"
        ".global k_shader_list\nk_shader_list:\n.incbin \"" DESNX_SHADER_LIST "\"\n.byte 0\n"
        ".global k_shader_list_end\nk_shader_list_end:\n.previous\n");
extern const char k_shader_list[], k_shader_list_end[];

int rsxc_shader_hlsl(int kind, const uint8_t *ucode, uint32_t len, uint32_t vp_start, int exp32, uint32_t cube,
                     uint32_t d2c, char *out, uint32_t cap);                 /* rsxc_shader.c */
uint64_t rsxc_program_hash64(int fragment, const uint8_t *ucode, uint32_t len);
uint64_t rsxc_ps_text_id(const uint8_t *ucode, uint32_t max, int exp32, uint32_t cube, uint32_t d2c, int no_alpha, int clamp);
void rsx_vp_set_fetch_spec(const unsigned short *key);                       /* rsx_vp_decompiler.c */

#define TEXT_CAP (1u << 20)
#define PROGS 4096
typedef struct { uint64_t h; const uint8_t *uc; uint32_t n; int fragment; } Prog;

static uint32_t be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint8_t *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = size > 0 ? (uint8_t *)malloc((size_t)size) : NULL;
    if (b && fread(b, 1, (size_t)size, f) != (size_t)size) { free(b); b = NULL; }
    fclose(f);
    *n = b ? (size_t)size : 0;
    return b;
}
/* Every Cg binary of a file, by its header (as Soulbrandt's des_prework.cpp finds the executable's). */
static void add_programs(const uint8_t *b, size_t size, Prog *t, unsigned *nt)
{
    for (size_t i = 0; i + 32 <= size && *nt < PROGS; i += 4) {
        const uint8_t *p = b + i;
        if (p[0] || p[1] || p[2] != 0x1B || (p[3] != 0x5B && p[3] != 0x5C)) continue;
        const uint32_t total = be(p + 8), prog = be(p + 20), sz = be(p + 24), at = be(p + 28);
        if (total <= 32 || total > size - i || at > total || sz > total - at || sz < 16 || (uint64_t)prog + 24 > total) continue;
        Prog *q = &t[*nt];
        q->fragment = p[3] == 0x5C;
        q->uc = p + at;
        q->n = sz;
        q->h = rsxc_program_hash64(q->fragment, q->uc, sz);
        (*nt)++;
    }
}
static int by_hash(const void *a, const void *b)
{
    const Prog *x = (const Prog *)a, *y = (const Prog *)b;
    return x->h != y->h ? (x->h < y->h ? -1 : 1) : x->fragment - y->fragment;
}

unsigned long long dk_shader_list_hash(void)
{
    unsigned long long h = 14695981039346656037ull;
    for (const char *p = k_shader_list; p < k_shader_list_end; p++) h = (h ^ (unsigned char)*p) * 1099511628211ull;
    return h;
}

int dk_shader_list_run(const char *usrdir, const char *eboot, int (*poll)(unsigned done, unsigned total),
                       void (*take)(int fragment, unsigned long long id, const char *text, size_t n))
{
    static const char *const k_files[] = {"dbgfont", "ds_filter", "ds_flver", "ds_menu", "ds_sfx"};
    uint8_t *file[6] = {0};
    Prog *t = (Prog *)malloc(PROGS * sizeof *t);
    char *text = (char *)malloc(TEXT_CAP);
    unsigned nt = 0, total = 0, done = 0, unknown = 0;
    int made = 0;
    for (int i = 0; t && text && i < 6; i++) {
        char path[640];
        size_t n;
        if (i < 5) snprintf(path, sizeof path, "%s/shader/%s.shaderbnd", usrdir, k_files[i]);
        else snprintf(path, sizeof path, "%s", eboot);
        file[i] = slurp(path, &n);
        if (file[i]) add_programs(file[i], n, t, &nt);
        else printf("[dk] shader list: %s is not there\n", path);
        if (poll) (void)poll(0, 1);
    }
    if (!nt) { made = -1; goto out; }
    qsort(t, nt, sizeof *t, by_hash);
    for (const char *p = k_shader_list; *p; p++) total += *p == '\n' && (p[1] == 'p' || p[1] == 'v');
    for (const char *l = k_shader_list, *e; *l; l = *e ? e + 1 : e) {
        e = strchr(l, '\n');
        if (!e) e = l + strlen(l);
        if (*l != 'p' && *l != 'v') continue;
        unsigned long long h;
        unsigned form = 0, cube = 0, d2c = 0;
        char fmt[72] = "";
        const int fragment = *l == 'p';
        if ((fragment ? sscanf(l + 1, " %llx %x %x %x", &h, &form, &cube, &d2c) != 4 : sscanf(l + 1, " %llx %x", &h, &form) != 2)) continue;
        if (!fragment && (size_t)(e - l) >= 21 + 64) memcpy(fmt, e - 64, 64);
        done++;
        if (poll && (done & 7) == 0 && poll(done, total)) break;
        const Prog k = {h, NULL, 0, fragment};
        const Prog *q = (const Prog *)bsearch(&k, t, nt, sizeof *t, by_hash);
        if (!q) { unknown++; continue; }
        int n;
        if (fragment)
            n = rsxc_shader_hlsl(form & 2 ? 3 : 1, q->uc, q->n, 0, (int)(form & 1), cube, d2c, text, TEXT_CAP);
        else {
            unsigned short key[16];
            for (int i = 0; fmt[0] && i < 16; i++) {
                char d[5];
                memcpy(d, fmt + i * 4, 4);
                d[4] = 0;
                key[i] = (unsigned short)strtoul(d, NULL, 16);
            }
            rsx_vp_set_fetch_spec(fmt[0] ? key : NULL);
            n = rsxc_shader_hlsl(form ? 2 : 0, q->uc, q->n, 0, 0, 0, 0, text, TEXT_CAP);
            rsx_vp_set_fetch_spec(NULL);
        }
        if (n <= 0) { unknown++; continue; }
        if (fragment && (form & 4))   /* as rsxc_pipeline.inc's fp_drop_alpha_test */
            for (char *at; (at = strstr(text, "    if (rsx_alphatest.x > 0.5 && ")) != NULL;) {
                char *end = strchr(at, '\n');
                if (!end) break;
                memmove(at, end + 1, strlen(end + 1) + 1);
            }
        take(fragment, fragment ? rsxc_ps_text_id(q->uc, q->n, (int)(form & 1), cube, d2c, (int)(form >> 2 & 1), (int)(form >> 1 & 1)) : 0,
             text, strlen(text));
        made++;
    }
    printf("[dk] shader list: %u lines, %d texts made from %u programs of the game's files, %u lines without theirs\n", total,
           made, nt, unknown);
out:
    for (int i = 0; i < 6; i++) free(file[i]);
    free(t);
    free(text);
    return made;
}
