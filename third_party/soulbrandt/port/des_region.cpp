/* des_region.cpp: the disc the game was lifted from (des_region.h), and the
 * language its text is shown in. */
#include "des_region.h"
#include "ps3emu/ppu_lift.h"   /* vm_read32, vm_write32 */
#include "ps3emu/ppu_patch.h"   /* the guard on mods' program patches */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

extern "C" {
uint8_t g_des_region = static_cast<uint8_t>(DesRegion::US);
}

const char* des_region_title_id(DesRegion r)
{
    return r == DesRegion::EU ? "BLES00932" : r == DesRegion::JP ? "BCJS30022" : r == DesRegion::ASIA ? "BCAS20071" : "BLUS30443";
}

extern "C" const char* cellGame_get_title_id(void);   /* cellGame.c: PARAM.SFO's TITLE_ID */
extern "C" void ps3_setenv(const char* name, const char* value);   /* boot_main.cpp: through the getenv cache */

/* From ps3_title_options_init, once PARAM.SFO is read: say which disc this is,
 * and warn when the game folder's PARAM.SFO is the other disc's (the program is
 * the lifted EBOOT's either way). */
extern "C" void des_region_check_title(void)
{
    const DesRegion r = des_region();
    const char* want = des_region_title_id(r);
    const char* id = cellGame_get_title_id();
    fprintf(stderr, "[des] disc: %s (%s)\n", want, r == DesRegion::EU ? "Europe" : r == DesRegion::JP ? "Japan" : r == DesRegion::ASIA ? "Asia" : "US");
    if (id && *id && strcmp(id, want) != 0)
        fprintf(stderr, "[des] the game folder's PARAM.SFO is %s, but the game was set up from %s's EBOOT\n", id, want);
}

namespace {

/* The discs' languages: DES_LANGUAGE's values, the PS3 system language each
 * one sets (PS3_SYS_LANG, ps3recomp's ps3emu/sys_lang.h), and for Japanese,
 * Chinese and Korean the game's language index (use_asian_text). The European
 * disc has all of them; the US disc has English and Japanese; the Asian disc
 * English, Chinese and Korean; the Japanese disc Japanese (on_this_disc). */
struct Language {
    const char* code;   /* DES_LANGUAGE */
    const char* sys;    /* PS3_SYS_LANG */
    const char* name;
    int index;          /* the game's language index to set, or -1: the game picks it from PS3_SYS_LANG */
};
constexpr Language kLanguages[] = {
    {"en", "en-gb", "English", -1},
    {"fr", "fr", "French", -1},
    {"de", "de", "German", -1},
    {"es", "es", "Spanish", -1},
    {"it", "it", "Italian", -1},
    {"ja", "ja", "Japanese", 0},
    {"zh-tw", "zh-tw", "Chinese (Traditional)", 3},
    {"ko", "ko", "Korean", 2},
};

const Language* language_of(const std::string& code)
{
    for (const Language& l : kLanguages)
        if (code == l.code) return &l;
    return nullptr;
}

bool on_this_disc(const Language& l)
{
    switch (des_region()) {
    case DesRegion::EU: return true;
    case DesRegion::JP: return strcmp(l.code, "ja") == 0;
    case DesRegion::ASIA: return strcmp(l.code, "en") == 0 || strcmp(l.code, "ko") == 0 || strcmp(l.code, "zh-tw") == 0;
    default: return strcmp(l.code, "en") == 0 || strcmp(l.code, "ja") == 0;
    }
}

/* The disc's language for the PC's language tag ("fr-fr", "zh-hant-tw"): the
 * one named by its first part, except Chinese, which the disc has only in
 * Traditional characters (Taiwan, Hong Kong, Macau). */
const Language* language_of_pc(const std::string& tag)
{
    const std::string first = tag.substr(0, tag.find('-'));
    if (first != "zh") return language_of(first);
    for (size_t at = tag.find('-'); at != std::string::npos;) {
        const size_t end = tag.find('-', at + 1);
        const std::string part = tag.substr(at + 1, end == std::string::npos ? std::string::npos : end - at - 1);
        if (part == "hant" || part == "tw" || part == "hk" || part == "mo") return language_of("zh-tw");
        at = end;
    }
    return nullptr;
}

/* The game's language index (US addresses; the European disc's are in
 * regions/BLES00932.inc). The program keeps its language as one index: 0
 * Japanese, 1 Asian English, 2 Korean, 3 Chinese, 4 US English, and on the
 * European disc 5-9 English (UK), German, French, Spanish, Italian. It fills
 * the word at first use, while the word is still -1: the European program
 * from the PS3 system language and only ever with 5-9, the US program always
 * with 4. The text files (msg/<language>/, and msg/ itself for Japanese), the
 * fonts (likewise) and the European menus' language folder all follow the
 * word. Two switches on it pick
 * other things by region, through jump tables of case offsets that the lifted
 * code reads as it runs. */
constexpr uint32_t kLanguageIndex = 0x019D8C88u;   /* the word, -1 until the game's first use */
constexpr uint32_t kGameParamCases = 0x00162D0Cu;  /* the balance file: 0-3 the Asian one, 4 and up GameParamNA */
constexpr uint32_t kOnlineTagCases = 0x00013874u;  /* the server info's tags (game server, interval) */

/* Japanese, Chinese and Korean. The disc carries the text and fonts for them
 * (the US disc for Japanese only), but its program never picks them: on a PS3
 * set to one of them it shows English. So the index is set here, before the
 * game runs. The entries for 0-3 in the two other switches are pointed at a
 * Western one's case, so the language changes only the text: the balance file
 * stays GameParamNA (as US English), and online uses the tags of the disc's
 * own English, which a server with the original servers' split sends to that
 * disc's world, not the Japanese one. False when the word is not the -1 the
 * disc starts with. */
bool use_asian_text(int index)
{
    const uint32_t word = DES_AT(kLanguageIndex);
    if (vm_read32(word) != 0xFFFFFFFFu) return false;
    const uint32_t param = DES_AT(kGameParamCases), tags = DES_AT(kOnlineTagCases);
    const uint32_t english = des_region() == DesRegion::EU ? 5 : 4;   /* UK English's case, or US English's */
    vm_write32(word, static_cast<uint32_t>(index));
    for (uint32_t i = 0; i <= 3; i++) {
        vm_write32(param + 4 * i, vm_read32(param + 4 * 4));   /* US English's: GameParamNA */
        vm_write32(tags + 4 * i, vm_read32(tags + 4 * english));
    }
    return true;
}

/* The OS's display language, as a lower-case language tag ("fr-fr",
 * "zh-hant-tw"), or "" when it gives none. Windows: the user's UI language.
 * Elsewhere: LC_ALL, then LC_MESSAGES, then LANG ("fr_FR.UTF-8"), as POSIX
 * orders them. */
std::string os_language()
{
    std::string name;
#ifdef _WIN32
    wchar_t buf[LOCALE_NAME_MAX_LENGTH] = {};
    if (LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), buf, LOCALE_NAME_MAX_LENGTH, 0) > 0)
        for (const wchar_t* p = buf; *p && *p < 128; p++) name += static_cast<char>(*p);
#else
    for (const char* var : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* v = getenv(var);
        if (v && *v) {
            name = v;
            break;
        }
    }
#endif
    std::string tag;   /* letters and dashes, up to the encoding (".UTF-8") or a modifier ("@euro") */
    for (char c : name) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c == '_') c = '-';
        if ((c < 'a' || c > 'z') && c != '-') break;
        tag += c;
    }
    return tag;
}

}  // namespace

/* From ps3_title_options_init, after settings.ini is read and the ELF is
 * loaded, before the guest runs: the disc's text language. DES_LANGUAGE picks
 * one of the disc's languages; empty (the default) is the PC's language when
 * the disc has it, else English. A PS3_SYS_LANG given at start wins, as on a
 * PS3 (Japanese, Chinese and Korean then show English). English on the US disc
 * is the runtime's own English (US), so nothing is set for it. */
extern "C" void des_region_language(void)
{
    if (const char* given = getenv("PS3_SYS_LANG"); given && *given) {
        fprintf(stderr, "[des] language: PS3_SYS_LANG=%s\n", given);
        return;
    }
    const char* chosen = getenv("DES_LANGUAGE");
    const bool from_pc = !chosen || !*chosen;
    const Language* l = from_pc ? language_of_pc(os_language()) : language_of(chosen);
    if (l && !on_this_disc(*l)) l = nullptr;
    if (!l) {
        if (!from_pc) fprintf(stderr, "[des] DES_LANGUAGE=%s is not one of the disc's languages\n", chosen);
        l = &kLanguages[0];
    }
    /* The Japanese and Asian programs pick their language from the PS3 system
     * language themselves, so only the system language is set for them. */
    if (l->index >= 0 && !des_region_asian() && !use_asian_text(l->index)) {
        fprintf(stderr, "[des] language: the game's language is already set, so not %s; English\n", l->name);
        l = &kLanguages[0];
    }
    if (des_region() != DesRegion::EU && l->index < 0) return;
    ps3_setenv("PS3_SYS_LANG", l->sys);
    fprintf(stderr, "[des] language: %s%s\n", l->name, from_pc ? " (the PC's language, else English)" : "");
}

/* Mods' program patches (des_region.h): every address in the tables is one the port's code reads or changes, so a
 * patch that writes over one of them is not applied: over its first four bytes, or the span below where the port
 * uses more. Code addresses don't get here: the runtime leaves code patches out first. */
namespace {

/* Where the port reads or changes more than an address's first four bytes, or beside it: a US address in the tables,
 * the offset from it and the size */
struct Span {
    uint32_t us;
    int32_t off;
    uint32_t size;
};
constexpr Span kSpans[] = {
    {0x016EBB98u, 0, 20},          /* des_respec.cpp kNoName: the missing-name text, ten UTF-16 units it writes */
    {kGameParamCases, 0, 0x14},    /* use_asian_text: cases 0-4 */
    {kOnlineTagCases, 0, 0x18},    /* and 0-5 */
    {0x019B5040u, -0x7624, 4},     /* the TOC (kToc): des_pantheon.cpp's param_file reads the slot at TOC - 0x7624 */
};
template <size_t N>
constexpr bool spans_on_every_disc(const Span (&spans)[N])
{
    for (const Span& s : spans)
        for (int r = 1; r < kDesRegions; r++)
            if (!des_region_detail::on_disc(static_cast<DesRegion>(r), s.us)) return false;
    return true;
}
static_assert(spans_on_every_disc(kSpans), "a span's US address is not in every table in port/regions/");

bool overlaps(uint32_t at, uint32_t n, uint32_t addr, uint32_t size)
{
    return addr < (uint64_t)at + n && at < (uint64_t)addr + size;
}

int des_patch_guard(uint32_t addr, uint32_t size, char* why, size_t cap)
{
    uint32_t hit = 0;
    for (const des_region_detail::Pair& p : des_region_detail::kEu) {   /* (each table lists every US address) */
        const uint32_t at = des_region_addr(p.us);
        if (at && at != kDesNotOnDisc && overlaps(at, 4, addr, size)) { hit = at; break; }
    }
    for (const Span& s : kSpans) {
        const uint32_t base = des_region_addr(s.us);
        if (!hit && base && base != kDesNotOnDisc && overlaps(base + (uint32_t)s.off, s.size, addr, size))
            hit = base + (uint32_t)s.off;
    }
    if (!hit) return 0;
    snprintf(why, cap, "it writes at 0x%08X, which the port's own code reads or changes (a setting may already do "
                       "what this patch does)", hit);
    return 1;
}

/* Installed as the program starts, in every build (des_boot's single exe, and des_host's): the guard reads the disc
 * when the runtime calls it, as the program loads, and by then the disc is known (des_game_host.cpp) */
struct PatchGuard {
    PatchGuard() { ppu_patch_set_guard(des_patch_guard); }
} s_patch_guard;

}  // namespace
