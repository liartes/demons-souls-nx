// DobbyInstrument's closure trampolines. Dobby's assembly for them is not built anywhere: it is GAS, which
// clang-cl does not assemble, and its CMake assembles every architecture's files, so an x86-64 Linux build fails
// on the arm64 ones. DobbyHook never calls them; the plugin interface has no DobbyInstrument.
#include <stdlib.h>
extern "C" void closure_trampoline_asm() { abort(); }
extern "C" void closure_trampoline_asm_end() { abort(); }
extern "C" void closure_bridge_asm() { abort(); }
