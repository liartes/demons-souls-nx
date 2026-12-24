/* plugin_load_check's stand-in for the game's module (des_game.dll / des_game.so): made-up game functions in a
 * library of their own, as the lift's functions are, big enough for an inline hook. Same layout as ppu_context. */
#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

typedef struct ctx {
    unsigned long long gpr[32];
    double fpr[32];
} ctx;

EXPORT void bank_load(ctx* c)   /* the sample plugin's target on the US disc */
{
    c->gpr[5] = c->gpr[3];
    c->gpr[6] = c->gpr[5] ^ 0x55;
    c->gpr[7] = c->gpr[6] + c->gpr[5];
    c->gpr[3] += 1000;
}

EXPORT void probe_target(ctx* c)   /* the probe plugin's */
{
    c->gpr[8] = c->gpr[3] ^ 0xAA;
    c->gpr[9] = c->gpr[8] + c->gpr[3];
    c->gpr[10] = c->gpr[9] * 3;
    c->gpr[3] += 1;
}
