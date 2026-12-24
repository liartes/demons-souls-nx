/* ppu_native_net.inc -- the game's online service (NexusRevolution2, 0x00E0B000-0x00EB0000), which this port leaves out: nobody
 * plays online here. Included by ppu_native.cpp, after ppu_native_ez.inc (ez_call). */
#include <unistd.h>

/* DES_ONLINE=1: the game's own code, both here and below. */
static int net_online(void)
{
    static int online = -1;
    if (online < 0) online = ps3_env_int("DES_ONLINE", 0);
    return online;
}

/* func_00E68598: the body of the service's threads (Main, Event, Surveillance; also Ranking, Matching and SessionSearch, which
 * the game makes once online): begins (virtual 3), then a round (virtual 5) and a sleep while its flag at 0x28 is set, then
 * ends (virtual 4). Here it begins, so that the game finds the service there and offline, does no round, and ends when asked to.
 * Main's rounds were 97 a second and 0.24 ms each (2.3 % of a core, Palace on the Erista). */
NATIVE(00E68598)
{
    if (net_online()) return 0;
    const uint32_t t = (uint32_t)ctx->gpr[3];
    ez_call(ctx, g32(g32(t) + 0x0Cu));
    while (vm_read8(t + 0x28u)) usleep(250000);
    ctx->gpr[3] = t;
    ez_call(ctx, g32(g32(t) + 0x10u));
    return 1;
}

/* func_00198718: the first state of NetworkCheckStep, which "Continue" and "New game" go through before the profiles. Offline,
 * the game showed "cannot connect to the server" (state 0x10), then "the game starts in offline mode" (0x11), each waiting for
 * its OK. Here it does what those states do besides their messages, the game set offline (0020EAE0) and the session closed
 * (0052C058), and goes to 0x13, which waits for any message still up and ends the step. */
NATIVE(00198718)
{
    if (net_online()) return 0;
    const uint32_t step = (uint32_t)ctx->gpr[3], toc = (uint32_t)ctx->gpr[2];
    const uint32_t session = g32(g32(g32(toc - 0x7C2Cu) - 0x7F7Cu));
    ctx->gpr[3] = 0;
    func_0020EAE0(ctx); DRAIN_TRAMPOLINE(ctx);
    ctx->gpr[3] = session;
    func_0052C058(ctx); DRAIN_TRAMPOLINE(ctx);
    vm_write32(step + 8u, 0x13u);
    return 1;
}
