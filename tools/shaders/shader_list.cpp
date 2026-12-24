/* shader_list.cpp -- makes assets/shader_list.txt, the recipes of the game's shaders that the NRO carries (docs/deko3d.md).
 *
 *   shader_list <PS3_GAME/USRDIR> <EBOOT.ELF> <pso index .tsv> <list> <folder of kept texts>...
 *
 * A line is one program text the renderer can ask for: which of the game's programs (a 64-bit fingerprint of its code) and
 * the state its text was made for. Nothing in it is the game's: the console makes the texts from the player's own files.
 *   p <fragment program> <1: 32-bit exports | 2: sprite-edge clamp | 4: no alpha test> <cube units> <depth-as-colour units>
 *   v <vertex program> <1: it fetches its vertices> [the 16 formats it was made for, 4 hex digits each]
 * First the texts the port has met (the folders: <shader cache>/dk/src of our consoles), then those of Soulbrandt's
 * pipeline index, met on a PC, whose rows say neither the alpha test nor the vertex formats. A kept text that no program
 * and state give (an older version's, a diagnostic's) is left out and counted. Built and run by tools/shaders/make.sh. */
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
extern "C" {
uint8_t* vm_base; uint8_t g_vm_pages[1 << 20];   /* (rsxc_shader.c's other half reads the guest: not used here) */
const char* gpu_sc_cache_dir(void) { return ""; }
u64 gpu_sc_key(const char* s, size_t n, const char* p)
{
    u64 h = 14695981039346656037ull;
    for (; *p; p++) h = (h ^ (u8)*p) * 1099511628211ull;
    h = (h ^ 0xFF) * 1099511628211ull;
    for (size_t i = 0; i < n; i++) h = (h ^ (u8)s[i]) * 1099511628211ull;
    return h;
}
int rsxc_shader_hlsl(int, const u8*, u32, u32, int, u32, u32, char*, u32);
u64 rsxc_program_hash64(int, const u8*, u32);
void rsx_vp_set_fetch_spec(const unsigned short*);
}
static std::string slurp(const std::filesystem::path& p) { std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }
static u32 be(const u8* p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static std::map<u64, std::string> s_prog[2];   /* vertex, fragment: the code by its fingerprint */
static char s_buf[1 << 20];

static void add_programs(const std::string& b)   /* every Cg binary in a file (as the port's src/gpu/rsxc_dk.c finds them) */
{
    for (size_t i = 0; i + 32 <= b.size(); i += 4) {
        const u8* p = (const u8*)b.data() + i;
        const u32 kind = be(p);
        if (kind != 0x1B5B && kind != 0x1B5C) continue;
        const u32 total = be(p + 8), prog = be(p + 20), sz = be(p + 24), at = be(p + 28);
        if (total <= 32 || total > b.size() - i || at > total || sz > total - at || sz < 16 || (u64)prog + 24 > total) continue;
        const int f = kind == 0x1B5C;
        s_prog[f].emplace(rsxc_program_hash64(f, p + at, sz), std::string((const char*)p + at, sz));
    }
}
struct Row { char k; u64 prog; u32 form, cube, d2c; std::string fmt; };
static std::string line_of(const Row& r)
{
    char t[160];
    if (r.k == 'p') snprintf(t, sizeof t, "p %016llx %x %x %x", (unsigned long long)r.prog, r.form, r.cube, r.d2c);
    else snprintf(t, sizeof t, "v %016llx %x%s%s", (unsigned long long)r.prog, r.form, r.fmt.empty() ? "" : " ", r.fmt.c_str());
    return t;
}
static std::string text_of(const Row& r)
{
    const std::string& c = s_prog[r.k == 'p'].at(r.prog);
    const u8* uc = (const u8*)c.data();
    if (r.k == 'v') {
        unsigned short key[16];
        for (int i = 0; i < 16 && !r.fmt.empty(); i++) key[i] = (unsigned short)strtoul(r.fmt.substr((size_t)i * 4, 4).c_str(), NULL, 16);
        if (!r.fmt.empty()) rsx_vp_set_fetch_spec(key);
        const int n = rsxc_shader_hlsl(r.form ? 2 : 0, uc, (u32)c.size(), 0, 0, 0, 0, s_buf, sizeof s_buf);
        rsx_vp_set_fetch_spec(NULL);
        return n > 0 ? s_buf : "";
    }
    if (rsxc_shader_hlsl(r.form & 2 ? 3 : 1, uc, (u32)c.size(), 0, (int)(r.form & 1), r.cube, r.d2c, s_buf, sizeof s_buf) <= 0) return "";
    if (r.form & 4)
        for (char* at; (at = strstr(s_buf, "    if (rsx_alphatest.x > 0.5 && ")) != NULL;) {
            char* end = strchr(at, '\n');
            if (!end) break;
            memmove(at, end + 1, strlen(end + 1) + 1);
        }
    return s_buf;
}
/* The formats a kept vertex text was made for, read back from its loads (rsx_vp_decompiler.c, emit_fetch_spec): "" for the
 * generic fetch. A wrong reading only gives another text, which is then not found. */
static std::string formats_of(const std::string& t)
{
    if (t.find("v[0] = asfloat(vf_raw.Load4(vf_desc + 16u));") == std::string::npos) return "";
    std::string out;
    for (int k = 0; k < 16; k++) {
        char head[80], digits[8];
        snprintf(head, sizeof head, "    { uint4 d = vf_raw.Load4(vf_desc + %du); uint a = d.x + (", k * 32);
        const size_t at = t.find(head);
        u32 z = 0;
        if (at != std::string::npos) {
            const std::string b = t.substr(at, t.find("\n    }\n", at) - at);
            const u32 dv = b.find("input.vid / d.w") != std::string::npos ? 1 : b.find("input.vid % d.w") != std::string::npos ? 2 : 0;
            const u32 al = b.find("uint4 w = uint4(") != std::string::npos;
            u32 n = 0;
            for (const char* c = "xyzw"; *c; c++) {
                char m[24];
                snprintf(m, sizeof m, "v[%d].%c = ", k, *c);
                if (b.find(m) != std::string::npos) n++;
            }
            const u32 type = b.find("vf_bswap") != std::string::npos || b.find("vf_be32") != std::string::npos ? 2
                             : b.find("f16tof32") != std::string::npos ? 3
                             : b.find("/ 65535.0") != std::string::npos ? 1
                             : b.find("/ 255.0") != std::string::npos ? 4
                             : b.find("vf_h16") != std::string::npos || b.find("vf_be16") != std::string::npos ? 5 : 7;
            z = type | n << 4 | dv << 8 | al << 12;
        }
        snprintf(digits, sizeof digits, "%04x", z);
        out += digits;
    }
    return out;
}
/* A vertex text of a diagnostic run (RSX_VS_CAPTURE, RSX_VP_ARL_EPS) as an ordinary run has it. */
static std::string plain(std::string t)
{
    std::string o;
    std::istringstream s(t);
    for (std::string l; std::getline(s, l);) {
        if (l.find("_arli") != std::string::npos || l.find("vf_raw.Store") != std::string::npos || l.find("_cap != 0u") != std::string::npos || l.find("uint _cap") != std::string::npos) continue;
        size_t at = l.find("RWByteAddressBuffer");
        if (at != std::string::npos) l.erase(at, 2);
        static const char eps[] = ") + 0.0009765625)";
        at = l.find(eps);
        const size_t fl = l.find("floor((");
        if (at != std::string::npos && fl != std::string::npos) { l.erase(at, sizeof eps - 2); l.erase(fl + 6, 1); }
        o += l + "\n";
    }
    return o;
}
int main(int argc, char** argv)
{
    if (argc < 5) { fprintf(stderr, "shader_list <USRDIR> <EBOOT.ELF> <index> <list> <kept texts>...\n"); return 2; }
    for (const char* n : {"dbgfont", "ds_filter", "ds_flver", "ds_menu", "ds_sfx"})
        add_programs(slurp(std::filesystem::path(argv[1]) / "shader" / (std::string(n) + ".shaderbnd")));
    add_programs(slurp(argv[2]));
    printf("%zu vertex and %zu fragment programs in the game's files\n", s_prog[0].size(), s_prog[1].size());

    std::vector<Row> index;
    std::set<std::string> in_index;
    {
        std::istringstream s(slurp(argv[3]));
        std::string l;
        while (std::getline(s, l)) {
            unsigned long long vp, fp;
            u32 a[12];
            if (l.empty() || l[0] == '#' ||
                sscanf(l.c_str(), "%llx %x %x %llx %x %x %x %x %x %x %x %x %x %x", &vp, &a[0], &a[1], &fp, &a[2], &a[3], &a[4],
                       &a[5], &a[6], &a[7], &a[8], &a[9], &a[10], &a[11]) < 14) continue;
            const Row r[2] = {{'p', fp, a[2] | a[5] << 1, a[3], a[4], ""}, {'v', vp, a[1], 0, 0, ""}};
            for (const Row& q : r)
                if (s_prog[q.k == 'p'].count(q.prog) && in_index.insert(line_of(q)).second) index.push_back(q);
        }
    }
    /* the texts by what they are: every fragment program in the index's states, with and without the alpha test, and plain
     * for the programs it lacks; vertex texts are tried program by program for the formats read in them */
    std::map<std::string, Row> by_text;
    auto know = [&](Row r) { const std::string t = text_of(r); if (!t.empty()) by_text.emplace(t, r); };
    std::set<std::pair<u32, u32>> units;
    std::set<u64> met;
    for (const Row& r : index) if (r.k == 'p') { units.insert({r.cube, r.d2c}); met.insert(r.prog); Row q = r; know(q); q.form |= 4; know(q); }
    for (const auto& p : s_prog[1]) if (!met.count(p.first))
        for (const auto& u : units) for (u32 f = 0; f < 8; f++) if (!(f & 2)) know({'p', p.first, f, u.first, u.second, ""});
    std::vector<Row> rows;
    std::set<std::string> lines;
    std::set<std::string> fmts;
    unsigned kept = 0, lost[2] = {0, 0}, form_only[4] = {0, 0, 0, 0};
    for (int i = 5; i < argc; i++)
        for (const auto& e : std::filesystem::directory_iterator(argv[i])) {
            const std::string name = e.path().filename().string();
            if (name.size() != 19) continue;
            const std::string t = plain(slurp(e.path()));
            Row r{0, 0, 0, 0, 0, ""};
            if (name[17] == 'p') { const auto f = by_text.find(t); if (f != by_text.end()) r = f->second; }
            else {
                const std::string fmt = formats_of(t);
                const u32 fetch = t.find("vf_desc") != std::string::npos;
                for (const auto& p : s_prog[0]) { const Row q{'v', p.first, fetch, 0, 0, fmt}; if (text_of(q) == t) { r = q; break; } }
            }
            if (!r.k) { lost[name[17] == 'p']++; continue; }
            kept++;
            if (r.k == 'v' && r.form && r.fmt.empty()) continue;   /* (reads any format: before VS_FETCH_SPEC, the heaviest to compile, no draw's now) */
            if (lines.insert(line_of(r)).second) { rows.push_back(r); if (!r.fmt.empty()) fmts.insert(r.fmt); }
        }
    std::map<std::string, unsigned> forms;
    for (const Row& r : rows) if (r.k == 'p') { Row q = r; q.form &= ~4u; forms[line_of(q)] |= r.form & 4 ? 1 : 2; }
    for (const auto& f : forms) form_only[f.second]++;
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return line_of(a) < line_of(b); });
    printf("kept texts: %u known, %u vertex and %u fragment ones not; %zu lines, %zu sets of vertex formats; fragment states met only "
           "without the alpha test %u, only with it %u, both %u\n", kept, lost[0], lost[1], rows.size(), fmts.size(), form_only[1], form_only[2], form_only[3]);
    const size_t own = rows.size();
    for (Row r : index) {
        if (r.k == 'v' && r.form) continue;   /* (its vertex formats are not in the index, and a program for any format is no draw's) */
        if (r.k == 'p') r.form |= 4;   /* (more of the states we met have it only without the test; both in the list, this one first) */
        if (lines.insert(line_of(r)).second) rows.push_back(r);
    }
    for (const Row& r : index) if (r.k == 'p' && lines.insert(line_of(r)).second) rows.push_back(r);
    std::ofstream o(argv[4]);
    o << "# demons-souls-nx shader list 1: what tools/shaders/shader_list.cpp says of it. Nothing here is the game's.\n";
    for (size_t i = 0; i < rows.size(); i++) { if (i == own) o << "# from Soulbrandt's pipeline index\n"; o << line_of(rows[i]) << "\n"; }
    printf("%s: %zu lines, %zu from the index\n", argv[4], rows.size(), rows.size() - own);
    return 0;
}
