/* nx_env.c -- getenv without a lock (with -Wl,--wrap=getenv,setenv,unsetenv,putenv).
 *
 * The runtime asks getenv for its ~700 diagnostic settings on per-draw and per-syscall paths. On Windows
 * boot_main.cpp has a cache for that, and on Linux getenv takes no lock; newlib's takes one, and a thread
 * moved off its core with it held stopped the renderer, the game's drawing thread, the vblank clock and
 * the SPUs for up to 8 ms at a time (1086 times in 2.5 s, 835 ms in all). Here a name is looked up once; a reader
 * takes no lock, a slot's key being published after its value. Values are copies, never freed: a reader may
 * still hold one after a setenv. */

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#define SLOTS 4096u     /* a power of two; names past that go to newlib's */

typedef struct {
    const char *key;
    const char *value;
} Slot;

static Slot s_slot[SLOTS];
static unsigned s_used;
static Mutex s_lock;

char *__real_getenv(const char *name);
int __real_setenv(const char *name, const char *value, int overwrite);
int __real_unsetenv(const char *name);
int __real_putenv(char *string);

static unsigned hash(const char *s)
{
    unsigned h = 2166136261u;
    for (; *s; s++)
        h = (h ^ (unsigned char)*s) * 16777619u;
    return h ^ (h >> 15);
}

static Slot *find(const char *name, bool *there)
{
    unsigned i = hash(name) & (SLOTS - 1);
    for (;; i = (i + 1) & (SLOTS - 1)) {     /* (never full: s_used stops at three quarters) */
        const char *k = __atomic_load_n(&s_slot[i].key, __ATOMIC_ACQUIRE);
        if (!k) {
            *there = false;
            return &s_slot[i];
        }
        if (!strcmp(k, name)) {
            *there = true;
            return &s_slot[i];
        }
    }
}

/* (with s_lock held) */
static void refresh(const char *name, bool add)
{
    bool there;
    Slot *s = find(name, &there);
    if (!there && (!add || s_used >= SLOTS / 4 * 3))
        return;
    const char *v = __real_getenv(name);
    char *key = there ? NULL : strdup(name);
    v = v ? strdup(v) : NULL;
    if (!there && !key)
        return;
    __atomic_store_n(&s->value, v, __ATOMIC_RELEASE);
    if (!there) {
        __atomic_store_n(&s->key, key, __ATOMIC_RELEASE);
        s_used++;
    }
}

char *__wrap_getenv(const char *name)
{
    if (!name || !*name)
        return NULL;
    bool there;
    Slot *s = find(name, &there);
    if (there)
        return (char *)__atomic_load_n(&s->value, __ATOMIC_ACQUIRE);
    mutexLock(&s_lock);
    refresh(name, true);
    mutexUnlock(&s_lock);
    s = find(name, &there);
    return there ? (char *)__atomic_load_n(&s->value, __ATOMIC_ACQUIRE) : __real_getenv(name);
}

int __wrap_setenv(const char *name, const char *value, int overwrite)
{
    mutexLock(&s_lock);
    const int rc = __real_setenv(name, value, overwrite);
    if (rc == 0)
        refresh(name, false);
    mutexUnlock(&s_lock);
    return rc;
}

int __wrap_unsetenv(const char *name)
{
    mutexLock(&s_lock);
    const int rc = __real_unsetenv(name);
    if (rc == 0)
        refresh(name, false);
    mutexUnlock(&s_lock);
    return rc;
}

int __wrap_putenv(char *string)
{
    char name[128];
    const size_t n = strcspn(string, "=");
    mutexLock(&s_lock);
    const int rc = __real_putenv(string);
    if (rc == 0 && n < sizeof name) {
        memcpy(name, string, n);
        name[n] = 0;
        refresh(name, false);
    }
    mutexUnlock(&s_lock);
    return rc;
}
