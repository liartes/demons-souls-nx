/* dk_store.c -- see dk_store.h. */
#include "dk_store.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NAME 24
#define SLOTS (1u << 14)
#define MOST_FILES (SLOTS / 4 * 3)
#define MOST_BYTES (192u << 20)
#define MAGIC 0x4B505344u          /* "DSPK" */
static const char k_head[16] = "DSNX shaders 1\n";

typedef struct { uint32_t magic, size; uint64_t sum; char name[NAME]; } Rec;
typedef struct { char name[NAME]; const uint8_t *p; uint32_t n; } Ent;

static Ent s_ent[MOST_FILES];
static uint16_t s_slot[SLOTS];     /* 1 + the entry */
static unsigned s_n;
static size_t s_bytes;
static char s_path[640];
static long s_end;                 /* where the next record goes; 0: no file yet */
static FILE *s_file;               /* open between dks_batch(1) and (0) */
static int s_batch, s_opened, s_defer;
static unsigned s_written;         /* entries in the file, or given up; under s_file_lk */
static int s_since;   /* s_since: records since the open; closed now and then, so that a console turned off keeps them */
static pthread_rwlock_t s_lk = PTHREAD_RWLOCK_INITIALIZER;
static pthread_mutex_t s_file_lk = PTHREAD_MUTEX_INITIALIZER;

static uint64_t sum_of(const uint8_t *p, size_t n)   /* FNV-1a, 8 bytes at a time */
{
    uint64_t h = 14695981039346656037ull, w;
    for (; n >= 8; p += 8, n -= 8) { memcpy(&w, p, 8); h = (h ^ w) * 1099511628211ull; h ^= h >> 32; }
    for (; n; p++, n--) h = (h ^ *p) * 1099511628211ull;
    return h;
}
static unsigned slot_of(const char *name)   /* its slot, or the free one where it goes (under the lock) */
{
    const uint64_t h = sum_of((const uint8_t *)name, strlen(name));
    unsigned i = (unsigned)(h ^ h >> 29) & (SLOTS - 1);
    while (s_slot[i] && strcmp(s_ent[s_slot[i] - 1].name, name)) i = (i + 1) & (SLOTS - 1);
    return i;
}
static int put(const char *name, const uint8_t *p, size_t n)   /* p is kept; under the lock */
{
    if (strlen(name) >= NAME || s_n >= MOST_FILES || s_bytes + n > MOST_BYTES) return 0;
    const unsigned i = slot_of(name);
    if (s_slot[i]) return 0;
    Ent *e = &s_ent[s_n];
    strcpy(e->name, name);
    e->p = p;
    e->n = (uint32_t)n;
    s_slot[i] = (uint16_t)++s_n;
    s_bytes += n;
    return 1;
}

void dks_open(const char *dir)
{
    if (s_opened) return;
    s_opened = 1;
    snprintf(s_path, sizeof s_path, "%s/shaders.pak", dir);
    FILE *f = fopen(s_path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = size > (long)sizeof k_head && size <= (long)MOST_BYTES ? (uint8_t *)malloc((size_t)size) : NULL;   /* (kept: the entries point into it) */
    setvbuf(f, NULL, _IONBF, 0);
    const size_t got = b ? fread(b, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got < sizeof k_head || memcmp(b, k_head, sizeof k_head)) { free(b); return; }   /* (written anew from its start) */
    size_t at = sizeof k_head;
    pthread_rwlock_wrlock(&s_lk);
    while (at + sizeof(Rec) <= got) {
        Rec r;
        memcpy(&r, b + at, sizeof r);
        if (r.magic != MAGIC || r.size > got - at - sizeof r || !memchr(r.name, 0, NAME) || sum_of(b + at + sizeof r, r.size) != r.sum)
            break;
        put(r.name, b + at + sizeof r, r.size);
        at += sizeof r + r.size;
    }
    pthread_rwlock_unlock(&s_lk);
    s_written = s_n;
    s_end = (long)at;
    if (at < got) printf("[dk] shaders.pak: %u bytes at its end are not whole records: written over\n", (unsigned)(got - at));
}

int dks_has(const char *name)
{
    pthread_rwlock_rdlock(&s_lk);
    const int ok = s_slot[slot_of(name)] != 0;
    pthread_rwlock_unlock(&s_lk);
    return ok;
}
int dks_read(const char *name, void **p, size_t *n)
{
    pthread_rwlock_rdlock(&s_lk);
    const unsigned i = s_slot[slot_of(name)];
    const Ent e = i ? s_ent[i - 1] : (Ent){0};
    pthread_rwlock_unlock(&s_lk);
    if (!i || !(*p = malloc(e.n ? e.n : 1))) return 0;   /* (an entry's bytes never move nor go) */
    memcpy(*p, e.p, e.n);
    *n = e.n;
    return 1;
}

static void write_rec(const char *name, const void *p, size_t n)   /* under s_file_lk */
{
    Rec r;
    memset(&r, 0, sizeof r);
    r.magic = MAGIC;
    r.size = (uint32_t)n;
    r.sum = sum_of((const uint8_t *)p, n);
    strcpy(r.name, name);
    FILE *f = s_file;
    if (!f) {
        f = fopen(s_path, s_end ? "r+b" : "wb");
        if (f && s_batch) { setvbuf(f, NULL, _IOFBF, 1u << 18); s_file = f; }
        if (f && !s_end) s_end = fwrite(k_head, 1, sizeof k_head, f) == sizeof k_head ? (long)sizeof k_head : 0;
        if (f && s_end) fseek(f, s_end, SEEK_SET);
    }
    const int ok = f && s_end && fwrite(&r, 1, sizeof r, f) == sizeof r && fwrite(p, 1, n, f) == n;
    if (ok) s_end += (long)(sizeof r + n);
    if (f && (!s_batch || !ok || ++s_since >= 32)) { fclose(f); s_file = NULL; s_since = 0; }   /* (a failed one: the next starts again from s_end) */
    static int said;
    if (!ok && !said++) printf("[dk] shaders.pak could not be written: the shaders made now are not kept\n");
}
int dks_unwritten(void) { return __atomic_load_n(&s_written, __ATOMIC_ACQUIRE) < dks_count(); }
void dks_flush(void)
{
    pthread_mutex_lock(&s_file_lk);
    for (;;) {
        Ent e = {0};
        pthread_rwlock_rdlock(&s_lk);
        const int more = s_written < s_n;
        if (more) e = s_ent[s_written];
        pthread_rwlock_unlock(&s_lk);
        if (!more) break;
        write_rec(e.name, e.p, e.n);
        __atomic_store_n(&s_written, s_written + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&s_file_lk);
}
void dks_defer(int on) { __atomic_store_n(&s_defer, on, __ATOMIC_RELEASE); }
void dks_add(const char *name, const void *p, size_t n)
{
    if (!s_opened || !n || strlen(name) >= NAME || dks_has(name)) return;
    uint8_t *own = (uint8_t *)malloc(n);
    if (!own) return;
    memcpy(own, p, n);
    pthread_rwlock_wrlock(&s_lk);
    const int ok = put(name, own, n);
    pthread_rwlock_unlock(&s_lk);
    if (!ok) free(own);
    else if (!__atomic_load_n(&s_defer, __ATOMIC_ACQUIRE)) dks_flush();
}
void dks_batch(int on)
{
    pthread_mutex_lock(&s_file_lk);
    s_batch = on;
    if (!on && s_file) { fclose(s_file); s_file = NULL; }
    pthread_mutex_unlock(&s_file_lk);
}

unsigned dks_count(void) { return __atomic_load_n(&s_n, __ATOMIC_ACQUIRE); }
int dks_at(unsigned i, const char **name)
{
    if (i >= dks_count()) return 0;
    *name = s_ent[i].name;
    return 1;
}
double dks_megabytes(void) { return (double)s_bytes / 1e6; }
