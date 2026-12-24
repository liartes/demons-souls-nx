// The button page on its own (button_pages.cpp): a made-up code map and texture pack read, the page decoded and drawn
// again for each device; and the menus' single buttons drawn. No game data. Exit code 0 when every check passes.
//   button_icons_check [--ccm <dsfont24.ccm> --tpf <dsfont24.tpf>] [--png <folder>]
// --ccm and --tpf read the player's own files in place of the made-up ones; --png writes each page drawn (level 0) and a
// sheet of the single buttons (singles.png) to the folder, to look at. Pages from the player's files hold the game's art: keep them out of the repository.
#include "button_pages.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "stb_image_write.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace bp = ui::button_pages;

namespace {

int g_fail = 0;
void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_fail++;
}

void put16(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    v[at] = uint8_t(x >> 8);
    v[at + 1] = uint8_t(x);
}
void put32(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    put16(v, at, x >> 16);
    put16(v, at + 2, x & 0xFFFF);
}
void putf(std::vector<uint8_t>& v, size_t at, float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    put32(v, at, x);
}

struct Made {
    uint32_t code;
    int x, y, w, h, page;
};
// The button characters at made-up places on page 0 (Select and Start wide, as the game's are), the copyright sign
// (not a button) beside them, and a letter on page 1.
std::vector<Made> made_cells() {
    const uint32_t codes[] = {0x2460, 0x2461, 0x2462, 0x2463, 0x2464, 0x2466, 0x2467, 0x2468, 0x2469, 0x246A,
                              0x246B, 0x246C, 0x246D, 0x246E, 0x2470, 0x2471, 0x32A4, 0x32A6, 0x32A7, 0x32A8};
    std::vector<Made> out;
    int i = 0;
    for (uint32_t c : codes) {
        out.push_back({c, 26 * (i % 19), 26 * (i / 19), 26, 26, 0});
        i++;
    }
    out.push_back({0x2465, 0, 52, 112, 26, 0});    // Select
    out.push_back({0x246F, 112, 52, 96, 26, 0});   // Start
    out.push_back({0x41, 0, 0, 13, 26, 1});        // 'A'
    return out;
}

std::vector<uint8_t> made_ccm(const std::vector<Made>& cells) {
    const size_t groups = 0x20, glyphs = groups + cells.size() * 12;
    std::vector<uint8_t> v(glyphs + cells.size() * 24);
    put32(v, 0, 0x00010000);
    put32(v, 4, uint32_t(v.size()));
    put16(v, 8, 26);
    put16(v, 0x0A, 512);
    put16(v, 0x0C, 512);
    put16(v, 0x0E, 32);
    put16(v, 0x10, uint32_t(cells.size()));
    put16(v, 0x12, uint32_t(cells.size()));
    put32(v, 0x14, uint32_t(groups));
    put32(v, 0x18, uint32_t(glyphs));
    for (size_t i = 0; i < cells.size(); i++) {
        const Made& m = cells[i];
        put32(v, groups + i * 12, m.code);
        put32(v, groups + i * 12 + 4, m.code);
        put32(v, groups + i * 12 + 8, uint32_t(i));
        const size_t g = glyphs + i * 24;
        putf(v, g, float(m.x) / 512.f);
        putf(v, g + 4, float(m.y) / 512.f);
        putf(v, g + 8, float(m.x + m.w) / 512.f);
        putf(v, g + 12, float(m.y + m.h) / 512.f);
        put16(v, g + 18, uint32_t(m.w));
        put16(v, g + 20, uint32_t(m.w));
        put16(v, g + 22, uint32_t(m.page));
    }
    return v;
}

constexpr uint32_t kLevels = 349552;   // a 512x512 DXT5 page and its smaller levels down to 1x1

// Two 512x512 DXT5 pages, transparent but for one opaque red block on page 0 at block (100, 100).
std::vector<uint8_t> made_tpf() {
    const uint32_t data = 0x80;
    std::vector<uint8_t> v(data + 2 * kLevels + 32, 0);
    std::memcpy(v.data(), "TPF", 4);
    put32(v, 4, uint32_t(v.size()));
    put32(v, 8, 2);
    for (uint32_t i = 0; i < 2; i++) {
        const size_t e = 0x10 + i * 0x20;
        put32(v, e, data + i * kLevels);
        put32(v, e + 4, kLevels);
        v[e + 8] = 5;
        put16(v, e + 12, 512);
        put16(v, e + 14, 512);
    }
    uint8_t* b = &v[data + (size_t(100) * 128 + 100) * 16];
    b[0] = b[1] = 255;   // alpha: 255, every texel
    b[8] = 0x00;         // colour 0 = 0xF800 (red), little-endian; colour 1 the same; picks 0
    b[9] = 0xF8;
    b[10] = 0x00;
    b[11] = 0xF8;
    return v;
}

// A menu pack: "Menu00" (512x512), "Menu08" (1024x512) and "Other" (512x512), DXT5, one level each, transparent but
// for Menu08's item-slot square (79,426, 19x19): dark, at 203 of 255, as the game's backing is.
std::vector<uint8_t> made_menu_tpf() {
    const struct {
        const char* name;
        uint32_t w, h;
    } tex[] = {{"Menu00", 512, 512}, {"Menu08", 1024, 512}, {"Other", 512, 512}};
    const uint32_t names = 0x10 + 3 * 0x20, data = 0x100;
    uint32_t total = data;
    for (const auto& t : tex) total += t.w * t.h;   // DXT5: one byte a texel
    std::vector<uint8_t> v(total, 0);
    std::memcpy(v.data(), "TPF", 4);
    put32(v, 4, total);
    put32(v, 8, 3);
    uint32_t at = data, name_at = names;
    for (uint32_t i = 0; i < 3; i++) {
        const size_t e = 0x10 + i * 0x20;
        put32(v, e, at);
        put32(v, e + 4, tex[i].w * tex[i].h);
        v[e + 8] = 5;
        v[e + 10] = 1;
        put16(v, e + 12, tex[i].w);
        put16(v, e + 14, tex[i].h);
        put32(v, e + 24, name_at);
        std::memcpy(&v[name_at], tex[i].name, std::strlen(tex[i].name) + 1);
        name_at += 16;
        if (i == 1)
            for (uint32_t by = 424 / 4; by < 448 / 4; by++)
                for (uint32_t bx = 76 / 4; bx < 100 / 4; bx++) {
                    uint8_t* b = &v[at + (size_t(by) * (tex[i].w / 4) + bx) * 16];
                    b[0] = b[1] = 203;   // alpha
                    b[8] = 0x82;         // colour 0x1082 (16, 16, 16), both ends; picks 0
                    b[9] = 0x10;
                    b[10] = 0x82;
                    b[11] = 0x10;
                }
        at += tex[i].w * tex[i].h;
    }
    return v;
}

bool read(const char* path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return !out.empty();
}

const uint8_t* at(const bp::Image& im, uint32_t x, uint32_t y) { return &im.rgba[(size_t(y) * im.width + x) * 4]; }

// A rectangle of a decoded page (RGBA, `width` wide) painted one colour.
void paint(std::vector<uint8_t>& rgba, uint32_t width, int x, int y, int w, int h, const uint8_t (&c)[4]) {
    for (int v = y; v < y + h; v++)
        for (int u = x; u < x + w; u++) std::memcpy(&rgba[(size_t(v) * width + size_t(u)) * 4], c, 4);
}

const bp::Cell* cell_of(const bp::Page& p, bp::Role r) {
    for (const bp::Cell& c : p.cells)
        if (c.role == r && !c.tile) return &c;
    return nullptr;
}

bool same(const uint8_t* p, const uint8_t (&c)[4]) { return std::memcmp(p, c, 4) == 0; }

// The most opaque texel in a cell of the drawn page (level 0).
int cell_alpha(const bp::Image& im, const bp::Cell& c, int scale) {
    int most = 0;
    for (int y = c.y * scale; y < (c.y + c.h) * scale; y++)
        for (int x = c.x * scale; x < (c.x + c.w) * scale; x++) most = std::max(most, int(at(im, uint32_t(x), uint32_t(y))[3]));
    return most;
}

}  // namespace

int main(int argc, char** argv) {
    const char* ccm_path = nullptr;
    const char* tpf_path = nullptr;
    const char* png = nullptr;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--ccm")) ccm_path = argv[i + 1];
        else if (!std::strcmp(argv[i], "--tpf")) tpf_path = argv[i + 1];
        else if (!std::strcmp(argv[i], "--png")) png = argv[i + 1];
    }
    std::vector<uint8_t> font;
    check(read(DES_UI_FONT, font), "the UI's font read (letters on the pages)");
    const bool own = ccm_path && tpf_path;

    std::vector<uint8_t> ccm, tpf;
    if (own) {
        check(read(ccm_path, ccm) && read(tpf_path, tpf), "the player's font files read");
    } else {
        ccm = made_ccm(made_cells());
        tpf = made_tpf();
    }
    const std::vector<bp::Page> pages = bp::read_font(ccm, tpf, "test");
    check(pages.size() == 1, "one page with button cells (not the letters' page)");
    if (pages.empty()) return 1;
    const bp::Page& page = pages[0];
    check(page.cells.size() == 21, "its 21 button cells (the copyright sign is not one)");
    check(page.fmt == 0x88 && page.level0 == 512u * 512u && page.width == 512 && page.height == 512,
          "a 512x512 DXT5 page, its level 0 the first 256 KB");
    if (!own) {
        check(page.index == 0 && page.data.size() == kLevels, "page 0, all its levels kept");
        bool wide = false;
        for (const bp::Cell& c : page.cells) wide = wide || (c.role == bp::kSelect && c.w == 112 && c.y == 52);
        check(wide, "Select's cell where the code map puts it, 112 wide");
        check(bp::read_font(std::vector<uint8_t>(ccm.begin(), ccm.begin() + 0x30), tpf, "cut").empty() &&
              bp::read_font(ccm, std::vector<uint8_t>(tpf.begin(), tpf.begin() + 0x20), "cut").empty(),
              "cut files read as no pages");
    }

    const std::vector<uint8_t> base = bp::decode(page);
    check(base.size() == 512u * 512u * 4, "the page decoded");
    if (!own) {
        const uint8_t* red = &base[(size_t(401) * 512 + 402) * 4];
        check(red[0] == 255 && red[1] == 0 && red[2] == 0 && red[3] == 255, "the red block decoded red and opaque");
        check(base[3] == 0, "the rest transparent");
    }

    bp::Spec xbox;
    xbox.kind = bp::Kind::Xbox;
    xbox.scale = 2;
    for (int i = 0; i < 16; i++) xbox.pad_map[i] = i;
    xbox.keys[bp::kKeyCross] = {'E', 0, "E", ""};
    const bp::Spec xn = bp::normalized(xbox);
    check(xn.keys[bp::kKeyCross].in == 0 && xn.pad_map[3] == 3, "a pad's page does not depend on the keys");
    bp::Spec ps = xbox;
    ps.kind = bp::Kind::PlayStation;
    check(bp::normalized(ps).scale == 1 && bp::describe(bp::normalized(ps)) == "PlayStation x1",
          "the game's own page: one, whatever the scale");

    const bp::Image xi = bp::draw(page, base, xn, font.empty() ? nullptr : font.data());
    size_t want = 0;
    for (uint32_t s = 1024; s; s /= 2) want += size_t(s) * s * 4;
    check(xi.width == 1024 && xi.height == 1024 && xi.levels == 11 && xi.rgba.size() == want,
          "drawn at 2x: 1024x1024 and 11 levels");
    bool all = true;
    for (const bp::Cell& c : page.cells) all = all && cell_alpha(xi, c, 2) > 200;
    check(all, "every button cell drawn");
    if (!own) {
        const uint8_t* red = at(xi, 805, 803);
        check(red[0] > 240 && red[1] < 16 && red[3] > 240, "the rest of the page kept (the red block, at 2x)");
        check(at(xi, 1000, 1000)[3] == 0, "empty places stay empty");
    }

    bp::Spec nin = xn;
    nin.kind = bp::Kind::Nintendo;
    nin.scale = 1;
    std::swap(nin.pad_map[12], nin.pad_map[14]);   // PAD_MAP triangle=cross, cross=triangle
    const bp::Image ni = bp::draw(page, base, bp::normalized(nin), font.empty() ? nullptr : font.data());
    check(ni.width == 512 && ni.levels == 10, "drawn at 1x: 512x512 and 10 levels");
    check(bp::describe(bp::normalized(nin)) == "Nintendo x1 triangle=cross cross=triangle", "PAD_MAP in the page's name");

    // The Steam Deck: every cell drawn, Xbox's letters without their colours (no green A on Cross's cell).
    bp::Spec deck = xn;
    deck.kind = bp::Kind::SteamDeck;
    const bp::Spec dn = bp::normalized(deck);
    check(bp::describe(dn) == "Steam Deck x2", "the Steam Deck's page named");
    const bp::Image di = bp::draw(page, base, dn, font.empty() ? nullptr : font.data());
    all = di.width == 1024 && di.levels == 11;
    for (const bp::Cell& c : page.cells) all = all && cell_alpha(di, c, 2) > 200;
    check(all, "the Steam Deck: every button cell drawn at 2x");
    if (const bp::Cell* cr = cell_of(page, bp::kCross)) {
        int green = -255, deck_green = -255;
        for (int y = cr->y * 2; y < (cr->y + cr->h) * 2; y++)
            for (int x = cr->x * 2; x < (cr->x + cr->w) * 2; x++) {
                const uint8_t* p = at(xi, uint32_t(x), uint32_t(y));
                const uint8_t* q = at(di, uint32_t(x), uint32_t(y));
                green = std::max(green, int(p[1]) - int(p[0]));
                deck_green = std::max(deck_green, int(q[1]) - int(q[0]));
            }
        check(green > 40 && deck_green < 12, "Cross: Xbox's green A, the Steam Deck's grey A");
    }

    // PlayStation with Triangle and Cross swapped: the game's own pictures change places, the rest stays.
    check(bp::untouched(bp::normalized(ps)) && !bp::untouched(xn), "PlayStation with no button moved: nothing drawn");
    bp::Spec psm = ps;
    std::swap(psm.pad_map[12], psm.pad_map[14]);
    psm = bp::normalized(psm);
    check(!bp::untouched(psm) && bp::describe(psm) == "PlayStation x1 triangle=cross cross=triangle",
          "PlayStation with buttons moved: drawn, PAD_MAP in its name");
    const bp::Cell* tri = cell_of(page, bp::kTriangle);
    const bp::Cell* cro = cell_of(page, bp::kCross);
    const bp::Cell* sq = cell_of(page, bp::kSquare);
    constexpr uint8_t kTeal[4] = {0, 200, 180, 255}, kBlue[4] = {60, 100, 220, 255}, kPink[4] = {230, 100, 160, 255};
    constexpr uint8_t kDisc[4] = {40, 40, 40, 255};
    std::vector<uint8_t> painted = base;
    if (tri && cro && sq) {
        paint(painted, 512, tri->x, tri->y, tri->w, tri->h, kTeal);
        paint(painted, 512, cro->x, cro->y, cro->w, cro->h, kBlue);
        paint(painted, 512, sq->x, sq->y, sq->w, sq->h, kPink);
        const bp::Image pi = bp::draw(page, painted, psm, font.empty() ? nullptr : font.data());
        check(pi.width == 512 && pi.levels == 10, "drawn at the game's size");
        const auto mid = [&](const bp::Cell* c) { return at(pi, uint32_t(c->x + c->w / 2), uint32_t(c->y + c->h / 2)); };
        check(same(mid(tri), kBlue) && same(mid(cro), kTeal), "Triangle's cell shows Cross's picture, Cross's Triangle's");
        check(same(mid(sq), kPink), "a button not moved stays as the game drew it");
        if (!own) check(same(at(pi, 402, 401), {255, 0, 0, 255}), "the rest of the page kept (the red block)");
    } else {
        check(false, "Triangle, Cross and Square on the page");
    }

    bp::Spec kb;
    kb.kind = bp::Kind::Keyboard;
    kb.scale = 4;
    const bp::Key keys[bp::kKeyTargets] = {
        {'F', 0, "F", ""}, {'R', 0, "R", ""}, {0x20, 0, "Space", ""}, {'E', 0, "E", ""}, {'G', 0, "G", ""},
        {0x1B, 0, "Esc", ""}, {0x100, 0, "", ""}, {0x100, 0x10, "", "Shift"}, {0x101, 0, "", ""},
        {0x101, 0xA2, "", "Ctrl"}, {'Q', 0, "Q", ""}, {'C', 0, "C", ""}, {0x26, 0, "", ""}, {0x28, 0, "", ""},
        {0x25, 0, "", ""}, {0x27, 0, "", ""}, {'W', 0, "W", ""}, {'S', 0, "S", ""}, {'A', 0, "A", ""},
        {'D', 0, "D", ""}};
    for (int t = 0; t < bp::kKeyTargets; t++) kb.keys[t] = keys[t];
    const bp::Image ki = bp::draw(page, base, bp::normalized(kb), font.empty() ? nullptr : font.data());
    all = ki.width == 2048 && ki.levels == 12;
    for (const bp::Cell& c : page.cells) all = all && cell_alpha(ki, c, 4) > 200;
    check(all, "the keyboard's page at 4x, every cell drawn");

    // The menu's sprites: two pages found by name and size, drawn at 2x at most.
    const std::vector<bp::Page> menu = bp::read_sprites(made_menu_tpf(), "menu");
    check(menu.size() == 2, "two menu pages with sprites (not the other texture)");
    if (menu.size() == 2) {
        const bp::Page& m0 = menu[0].width == 512 ? menu[0] : menu[1];
        const bp::Page& m8 = menu[0].width == 1024 ? menu[0] : menu[1];
        int spare = 0, emboss = 0;
        for (const bp::Cell& c : m0.cells) spare += c.spare, emboss += c.emboss != 0;
        check(m0.cells.size() == 8 && spare == 2 && emboss == 4 && m8.cells.size() == 1 && m8.cells[0].tile && m8.max_scale == 2,
              "Menu00's two round buttons (and two spare), its embossed L2 and R2, Menu08's item-slot square");
        check(m8.level0 == 1024u * 512u && m8.data.size() == m8.level0, "Menu08 as stored: one level");
        bp::Spec big = xn;
        big.scale = 4;
        const std::vector<uint8_t> mb = bp::decode(m8);
        const bp::Image mi = bp::draw(m8, mb, bp::normalized(big), font.empty() ? nullptr : font.data());
        check(mi.width == 2048 && mi.height == 1024, "a menu page at 4x drawn at 2x");
        const bp::Cell& t = m8.cells[0];
        const uint8_t* edge = at(mi, uint32_t(t.x * 2 + 1), uint32_t(t.y * 2 + 1));
        const uint8_t* back = at(mi, uint32_t((t.x + 2) * 2 + 1), uint32_t((t.y + 2) * 2 + 1));
        check(edge[3] > 190 && edge[3] < 215 && edge[0] < 40 && back[3] > 190 && back[3] < 215 && back[0] < 40,
              "the square's backing kept, dark at the game's alpha");
        int bright = 0;
        for (int y = (t.y + 3) * 2; y < (t.y + t.h - 3) * 2; y++)
            for (int x = (t.x + 3) * 2; x < (t.x + t.w - 3) * 2; x++) {
                const uint8_t* p = at(mi, uint32_t(x), uint32_t(y));
                bright = std::max(bright, int(std::max(p[0], std::max(p[1], p[2]))));
            }
        check(font.empty() || bright > 120, "the Xbox X drawn on the square");

        // PlayStation with Square and Cross swapped. Menu00's □ takes the spare Cross beside it, pixel for pixel; the
        // item slot's square takes a Cross symbol (the largest: Menu00's), bare, on its own backing.
        std::vector<uint8_t> m0b = bp::decode(m0);
        paint(m0b, 512, 192, 32, 32, 32, kDisc);
        paint(m0b, 512, 202, 42, 12, 12, kBlue);
        bp::Spec sqx = ps;
        std::swap(sqx.pad_map[14], sqx.pad_map[15]);
        sqx = bp::normalized(sqx);
        const std::vector<bp::Source> pictures{{&page, &painted}, {&m0, &m0b}};
        const bp::Image m0i = bp::draw(m0, m0b, sqx, font.empty() ? nullptr : font.data(), pictures);
        check(same(at(m0i, 160 + 2, 2), kDisc) && same(at(m0i, 160 + 12, 12), kBlue) &&
              same(at(m0i, 192 + 12, 32 + 12), kBlue) && at(m0i, 160 + 16, 32 + 16)[3] == 0,
              "Menu00's □ shows its spare Cross; ○ and the spare stay");
        const bp::Image m8i = bp::draw(m8, mb, sqx, font.empty() ? nullptr : font.data(), pictures);
        check(m8i.width == 1024, "the menu page moved at the game's size");
        const uint8_t* centre = at(m8i, uint32_t(t.x + t.w / 2), uint32_t(t.y + t.h / 2));
        const uint8_t* inner = at(m8i, uint32_t(t.x + 2), uint32_t(t.y + 2));
        const uint8_t* rim = at(m8i, uint32_t(t.x + 1), uint32_t(t.y + 1));
        check(centre[2] > 200 && centre[0] < 80 && centre[3] > 240, "the item slot's square shows Cross's blue symbol");
        check(inner[3] > 190 && inner[3] < 215 && inner[0] < 40 && rim[3] > 190 && rim[3] < 215 && rim[0] < 40,
              "the square's backing kept around it, not the disc");
        const bp::Image m0x = bp::draw(m0, m0b, xn, font.empty() ? nullptr : font.data());
        check(m0x.width == 1024 && same(at(m0x, 2 * (192 + 12), 2 * (32 + 12)), kBlue),
              "a spare picture is never drawn over (Xbox, at 2x)");
    }

    // ---- The menus' single buttons (draw_single): each pad's buttons, PlayStation's drawn in the same style, and keys ----
    const unsigned char* letters = font.empty() ? nullptr : font.data();
    std::vector<std::vector<bp::Single>> sheet;   // --png: a row per device
    {
        constexpr int kH = 48;
        bool all = true;
        for (bp::Kind kind : {bp::Kind::PlayStation, bp::Kind::Xbox, bp::Kind::Nintendo, bp::Kind::SteamDeck}) {
            sheet.emplace_back();
            for (int p = -1; p < 16; p++) {
                const bp::Single s{kind, p, p < 0 ? 5u : 0u, {}};
                sheet.back().push_back(s);
                // PlayStation's Select and Start: a pill with the word on it; every other button square.
                const bool pill = kind == bp::Kind::PlayStation && (p == 0 || p == 3);
                const float ratio = bp::single_ratio(s, letters);
                const int w = int(std::lround(float(kH) * ratio));
                const bp::Image im = bp::draw_single(s, w, kH, letters);
                all = all && im.width == uint32_t(w) && im.height == kH && im.levels == 1 && im.premultiplied &&
                      at(im, uint32_t(w / 2), kH / 2)[3] > 200 && at(im, 1, 1)[3] == 0 &&
                      (pill ? !letters || ratio > 1.5f : ratio == 1.f);
            }
        }
        check(all, "every pad button drawn on its own at its size, opaque in the middle; PlayStation's Select and "
                   "Start wide pills, the rest square");
        // The most of `f` over a picture's pixels: PlayStation's shapes in their colours.
        const auto most = [&](int pad, auto f) {
            const bp::Image im = bp::draw_single({bp::Kind::PlayStation, pad, 0, {}}, kH, kH, letters);
            int m = -255;
            for (uint32_t y = 0; y < kH; y++)
                for (uint32_t x = 0; x < kH; x++) m = std::max(m, f(at(im, x, y)));
            return m;
        };
        check(most(14, [](const uint8_t* p) { return int(p[2]) - int(p[0]); }) > 60, "PlayStation's Cross blue");
        check(most(13, [](const uint8_t* p) { return int(p[0]) - int(p[2]); }) > 80, "its Circle red");
        check(most(12, [](const uint8_t* p) { return int(p[1]) - int(p[0]); }) > 80, "its Triangle green");
        check(most(15, [](const uint8_t* p) { return std::min(int(p[0]), int(p[2])) - int(p[1]); }) > 40, "its Square pink");

        const bp::Single enter{bp::Kind::Keyboard, -1, 0, {0x0D, 0, "Enter", ""}};
        const bp::Single letter{bp::Kind::Keyboard, -1, 0, {'P', 0, "P", ""}};
        const bp::Single up{bp::Kind::Keyboard, -1, 0, {0x26, 0, "", ""}};
        const float wide = bp::single_ratio(enter, letters);
        check(!letters || (wide > 1.3f && wide < 2.5f), "Enter's cap as wide as its word");
        check(bp::single_ratio(letter, letters) == 1.f && bp::single_ratio(up, letters) == 1.f, "a letter and an arrow key square");
        const int ew = int(std::lround(float(kH) * wide));
        const bp::Image ei = bp::draw_single(enter, ew, kH, letters);
        check(ei.width == uint32_t(ew) && at(ei, 3, kH / 2)[3] > 200 && at(ei, uint32_t(ew - 4), kH / 2)[3] > 200,
              "a wide key's cap fills its width");
        check(bp::draw_single(enter, 0, kH, letters).rgba.empty(), "no picture at no size");
        sheet.push_back({enter, {bp::Kind::Keyboard, -1, 0, {0x1B, 0, "Esc", ""}}, {bp::Kind::Keyboard, -1, 0, {0x10, 0, "Shift", ""}},
                         letter, up, {bp::Kind::Keyboard, -1, 0, {0x28, 0, "", ""}}, {bp::Kind::Keyboard, -1, 0, {0x25, 0, "", ""}},
                         {bp::Kind::Keyboard, -1, 0, {0x27, 0, "", ""}}});
    }

    if (png) {
        // The single buttons, a row per device, at 48 pixels high (straight alpha, as a PNG is).
        constexpr int kH = 48, kGap = 6;
        int sw = 0;
        for (const auto& row : sheet) {
            int w = 0;
            for (const bp::Single& s : row) w += int(std::lround(float(kH) * bp::single_ratio(s, letters))) + kGap;
            sw = std::max(sw, w);
        }
        const int sh = int(sheet.size()) * (kH + kGap);
        std::vector<uint8_t> rgba(size_t(sw) * size_t(sh) * 4, 0);
        for (size_t r = 0; r < sheet.size(); r++) {
            int x0 = 0;
            for (const bp::Single& s : sheet[r]) {
                const int w = int(std::lround(float(kH) * bp::single_ratio(s, letters)));
                const bp::Image im = bp::draw_single(s, w, kH, letters);
                for (int y = 0; y < kH; y++)
                    for (int x = 0; x < w; x++) {
                        const uint8_t* q = at(im, uint32_t(x), uint32_t(y));
                        uint8_t* o = &rgba[((size_t(r) * (kH + kGap) + size_t(y)) * size_t(sw) + size_t(x0 + x)) * 4];
                        for (int ch = 0; ch < 3; ch++) o[ch] = q[3] ? uint8_t(std::min(255, (int(q[ch]) * 255 + q[3] / 2) / q[3])) : 0;
                        o[3] = q[3];
                    }
                x0 += w + kGap;
            }
        }
        const std::string singles = std::string(png) + "/singles.png";
        const bool wrote = stbi_write_png(singles.c_str(), sw, sh, 4, rgba.data(), sw * 4);
        std::printf("%s %s\n", wrote ? "wrote" : "could not write", singles.c_str());

        const struct {
            const char* name;
            const bp::Image* im;
        } out[] = {{"xbox_2x.png", &xi}, {"nintendo_1x.png", &ni}, {"keyboard_4x.png", &ki}, {"steamdeck_2x.png", &di}};
        for (const auto& o : out) {
            const std::string path = std::string(png) + "/" + o.name;
            // The top of the page, where the cells are: 128 rows of the game's at the page's scale.
            const int rows = int(o.im->height) / 4;
            const bool ok = stbi_write_png(path.c_str(), int(o.im->width), rows, 4, o.im->rgba.data(), int(o.im->width) * 4);
            std::printf("%s %s\n", ok ? "wrote" : "could not write", path.c_str());
        }
    }
    std::printf("%s\n", g_fail ? "FAILED" : "ALL PASS");
    return g_fail ? 1 : 0;
}
