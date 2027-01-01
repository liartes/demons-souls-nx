/* Trophies saved one after another where rename() refuses a name that exists, as Horizon's FAT does (every save after the
 * first one was lost), and read again after a power cut between the two renames.
 * gcc -std=gnu17 -I include libs/network/tests/test_trophy_save.c libs/system/cellSysutil.c -pthread -o test_trophy_save
 */
#include <errno.h>
#include <stdio.h>
#include <unistd.h>
static int refuse = 1, cut_after = -1, renames;
static int fat_rename(const char* from, const char* to)
{
    if (refuse && access(to, F_OK) == 0) { errno = EEXIST; return -1; }
    if (cut_after >= 0 && renames >= cut_after) { errno = EIO; return -1; }
    renames++;
    return (rename)(from, to);
}
#define rename(a, b) fat_rename(a, b)
#include "../sceNpTrophy.c"
#include "../np_trophy_set.c"
#include <assert.h>
uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_lockline_lock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void spu_lockline_unlock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
/* g_ps3_guest_caller is cellSysutil.c's, which this test links: a second
 * definition here is a duplicate symbol under -fno-common (every current
 * gcc and clang). */
/* No trophy set on disk: registration falls back to the placeholder set. */
void sys_fs_translate_path(const char* p, char* host, int n) { snprintf(host, (size_t)n, "/nonexistent%s", p); }
const char* cellGame_get_title_id(void) { return ""; }
/* What cellSysutilCheckCallback also pumps (cellMsgDialog.c, np_psnr.c), not linked here */
void cellMsgDialog_tick(void) {}
void np_psnr_pump(void) {}
static int count(TrophyContext* c) { int n = 0; trophy_load(c); for (int i = 0; i < SCE_NP_TROPHY_MAX_NUM_TROPHIES; i++) n += c->prog.unlocked[i]; return n; }
int main(void)
{
    char root[] = "/tmp/ps3recomp-trophy-XXXXXX", path[1024], other[1100];
    assert(mkdtemp(root));
    vm_base = calloc(1, 65536); assert(vm_base);
    strcpy((char*)vm_base + 0x400, root);
    sceNpTrophySetStoragePath((void*)0x400);
    static TrophyContext c, r;
    strcpy(c.id, "NPWR00000"); strcpy(r.id, "NPWR00000");
    for (refuse = 0; refuse < 2; refuse++)
        for (int i = 0; i < 38; i++) {
            c.prog.unlocked[i] = 1; c.prog.unlock_time[i] = 1000 + i;
            assert(trophy_save(&c) == 0 && !c.dirty);
            r = c; assert(count(&r) == (refuse ? 38 : i + 1) && r.prog.unlock_time[i] == 1000u + i);
        }
    trophy_file_path(c.id, c.num, path, sizeof path);
    snprintf(other, sizeof other, "%s.old", path); assert(access(other, F_OK) != 0);
    snprintf(other, sizeof other, "%s.tmp", path); assert(access(other, F_OK) != 0);
    /* the power cut: the old file has stepped aside, the new one is not in */
    snprintf(other, sizeof other, "%s.old", path); assert((rename)(path, other) == 0);
    r = c; assert(count(&r) == 38);
    assert(trophy_save(&r) == 0 && access(path, F_OK) == 0 && access(other, F_OK) != 0);
    /* the second rename fails: the old file is back */
    renames = 0; cut_after = 1; assert(trophy_save(&c) == -1 && c.dirty); cut_after = -1;
    r = c; assert(count(&r) == 38);
    unlink(path); unlink(other); assert(rmdir(root) == 0);
    puts("Trophies saved again and again, with a rename that replaces and one that refuses");
}
