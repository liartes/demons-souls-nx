// nx_button_icons.cpp -- the Switch's buttons in the game's prompts, in place of the PS3's (the user's wish, 2026-12-23).
//
// The prompts are text: each button is a character of the menu font, a picture on one 512x512 page of it, and three more are
// sprites of menu.tpf. Soulbrandt's button_pages.cpp (its docs/138-button-icons.md) finds those pages in the player's own files
// and draws the cells again, by place: Cross is B, Circle A, Square Y, Triangle X, then L ZL R ZR, - and +. Its button_icons.cpp,
// which does the rest, lives in the UI this build has not; this is what the Switch needs of it. The renderer asks about each
// texture of a page's shape (rsx_texture_override.h); the pages it met are drawn on a thread of the lowest priority, once, and the
// game's own show until then.
// DES_GLYPHS (settings.txt): auto or nintendo (default), xbox, playstation (the game's own). They follow PAD_MAP.
#include "button_pages.hpp"
#include "nx_place.h"
#include "rsx_texture_override.h"
#include "AlegreyaSans-Bold_ttf.h"

#include <pthread.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bp = ui::button_pages;

namespace {

struct Known {
    bp::Page page;
    std::atomic<bool> seen{false};
    std::atomic<bp::Image*> image{nullptr};   // kept: a texture that comes back asks again
};
std::vector<std::unique_ptr<Known>> s_pages;   // filled before the first question, then only read
bp::Spec s_spec;
pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t s_cv = PTHREAD_COND_INITIALIZER;
bool s_work;

bool read_file(const std::string& path, std::vector<uint8_t>& out)
{
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    struct stat st;
    const bool ok = !fstat(fileno(f), &st) && st.st_size > 0 && st.st_size < 64 << 20;
    out.resize(ok ? size_t(st.st_size) : 0);
    const bool all = ok && std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return all;
}

void add(std::vector<bp::Page>&& pages)
{
    for (bp::Page& p : pages) {
        if (std::any_of(s_pages.begin(), s_pages.end(), [&](const auto& k) { return k->page.data == p.data; })) continue;
        s_pages.push_back(std::make_unique<Known>());
        s_pages.back()->page = std::move(p);
    }
}

// The renderer's question, on its thread.
int ask(void*, const uint8_t* guest, uint32_t bytes, uint32_t width, uint32_t height, uint32_t, rsx_texture_override_image* out)
{
    for (const auto& k : s_pages) {
        const bp::Page& p = k->page;
        if (p.width != width || p.height != height || bytes != p.level0 || std::memcmp(guest, p.data.data(), p.level0)) continue;
        if (const bp::Image* im = k->image.load(std::memory_order_acquire)) {
            *out = {im->rgba.data(), im->width, im->height, im->levels, RSX_TEXTURE_OVERRIDE_RGBA8};
            return 1;
        }
        if (!k->seen.exchange(true)) {
            pthread_mutex_lock(&s_mu);
            s_work = true;
            pthread_cond_signal(&s_cv);
            pthread_mutex_unlock(&s_mu);
        }
        return 0;
    }
    return 0;
}

// The game tints its text, pictures included, with a brown that leaves these letters darker than the words beside them: the
// greys (not the yellow arrows) go from 24-178 to 56-245, as ds2-nx's light letters on a controller's dark grey.
void tone(bp::Image& im, const bp::Page& page)
{
    uint8_t to[256];
    for (int v = 0; v < 256; v++) to[v] = uint8_t(v < 24 ? v * 56 / 24 : std::min(255, 56 + (v - 24) * (245 - 56) / (178 - 24)));
    uint8_t* level = im.rgba.data();
    for (uint32_t w = im.width, h = im.height, l = 0; l < im.levels; l++) {
        for (const bp::Cell& c : page.cells) {
            if (c.spare) continue;
            const uint32_t x0 = uint32_t(c.x) * w / page.width, x1 = uint32_t(c.x + c.w) * w / page.width;
            const uint32_t y0 = uint32_t(c.y) * h / page.height, y1 = uint32_t(c.y + c.h) * h / page.height;
            for (uint32_t y = y0; y < y1; y++)
                for (uint8_t *p = level + (size_t(y) * w + x0) * 4, *end = p + size_t(x1 - x0) * 4; p < end; p += 4)
                    if (std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]}) < 24)
                        for (int k = 0; k < 3; k++) p[k] = to[p[k]];
        }
        level += size_t(w) * h * 4;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
}

// PAD_MAP: "game=pad" pairs, as cellPad reads them; of "r1=r1|square", the first.
void pad_map(const char* map)
{
    const auto index = [](const std::string& name) {
        for (int i = 0; i < 16; i++)
            if (!strcasecmp(name.c_str(), bp::kPadNames[i])) return i;
        return -1;
    };
    const std::string m = map ? map : "";
    for (size_t at = 0; at < m.size();) {
        const size_t end = std::min(m.find_first_of(", ;", at), m.size());
        const std::string pair = m.substr(at, end - at);
        if (const size_t eq = pair.find('='); eq != std::string::npos) {
            const int game = index(pair.substr(0, eq)), pad = index(pair.substr(eq + 1, pair.find('|') - eq - 1));
            if (game >= 0 && pad >= 0) s_spec.pad_map[size_t(game)] = pad;
        }
        at = end + 1;
    }
}

void* worker(void* arg)
{
    nx_place("dkprep");   // (the shader preparation's place: the lowest priority, any core)
    const std::string usrdir = static_cast<const char*>(arg);
    // The languages' fonts beside the first: the page is the same in most, and kept once.
    for (const char* d : {"", "/na_english", "/asia_english", "/tchinese", "/korean"}) {
        std::vector<uint8_t> ccm, tpf;
        if (read_file(usrdir + "/font" + d + "/dsfont24.ccm", ccm) && read_file(usrdir + "/font" + d + "/dsfont24.tpf", tpf))
            add(bp::read_font(ccm, tpf, std::string("font") + d));
    }
    {
        std::vector<uint8_t> menu;
        if (read_file(usrdir + "/menu/menu.tpf", menu)) add(bp::read_sprites(menu, "menu.tpf"));
    }
    std::printf("[icons] %zu pages with buttons in the game's files: %s\n", s_pages.size(), bp::describe(s_spec).c_str());
    for (const auto& k : s_pages) rsx_texture_override_watch(k->page.width, k->page.height, k->page.fmt, ask, nullptr);
    while (!s_pages.empty()) {
        pthread_mutex_lock(&s_mu);
        while (!s_work) pthread_cond_wait(&s_cv, &s_mu);
        s_work = false;
        pthread_mutex_unlock(&s_mu);
        for (const auto& k : s_pages) {
            if (!k->seen.load() || k->image.load()) continue;
            bp::Image* const im = new bp::Image(bp::draw(k->page, bp::decode(k->page), s_spec, AlegreyaSans_Bold_ttf));
            if (s_spec.kind == bp::Kind::Nintendo) tone(*im, k->page);
            k->image.store(im, std::memory_order_release);
            std::printf("[icons] the game's page %d of %s drawn\n", k->page.index, k->page.from.c_str());
            rsx_texture_override_changed();
        }
    }
    return nullptr;
}

}  // namespace

extern "C" void nx_button_icons_start(const char* usrdir)
{
    const char* e = std::getenv("DES_GLYPHS");
    if (e && !strcasecmp(e, "playstation")) return;
    s_spec.kind = e && !strcasecmp(e, "xbox") ? bp::Kind::Xbox : bp::Kind::Nintendo;
    const char* scale = std::getenv("RSX_SCALE");
    s_spec.scale = std::clamp(((scale ? std::atoi(scale) : 100) + 99) / 100, 1, 4);
    for (int i = 0; i < 16; i++) s_spec.pad_map[size_t(i)] = i;
    pad_map(std::getenv("PAD_MAP"));
    s_spec = bp::normalized(s_spec);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 1u << 20);
    if (!pthread_create(&t, &a, worker, strdup(usrdir))) pthread_detach(t);
    pthread_attr_destroy(&a);
}
