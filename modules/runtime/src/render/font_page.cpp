/* Runtime shared font page bookkeeping (see font_page.h). */
#include "font_page.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace maque::rt {
namespace {

std::map<const void*, FontPageSet> g_font_page_sets;

bool env_disables() {
    const char* v = std::getenv("MAQUE_FONT_PAGE");
    if (!v || !*v) return false;
    std::string s(v);
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s == "0" || s == "off" || s == "false" || s == "no";
}

/* Conservative per-row height for a rounded ppem. Actual glyph heights usually fit;
 * a taller glyph closes the current row and starts a fresh one (see add_glyph). */
uint32_t row_height_for(uint32_t size_q, int gh) {
    const uint32_t base = (uint32_t)std::ceil((double)size_q * 1.4) + 2u;
    const uint32_t need = (uint32_t)gh + kFontPagePadding * 2u;
    return std::max(base, need);
}

}  // namespace

FontPageSet& font_page_set_for(const void* engine) {
    FontPageSet& set = g_font_page_sets[engine];
    if (!set.env_parsed) (void)font_page_parse_env(set);
    return set;
}

bool font_page_parse_env(FontPageSet& set) {
    if (!set.env_parsed) {
        set.env_parsed = true;
        set.enabled = !env_disables();
        if (const char* h = std::getenv("MAQUE_FONT_PAGE_H")) {
            const unsigned long v = std::strtoul(h, nullptr, 10);
            if (v >= 64 && v <= 8192) set.max_h = (uint32_t)v;
        }
    }
    return set.enabled;
}

void font_page_reset(const void* engine) {
    g_font_page_sets.erase(engine);
}

void font_page_retire_textures(FontPageSet& set, std::vector<int>& retired) {
    for (auto& kv : set.pages)
        if (kv.second.texture >= 0) retired.push_back(kv.second.texture);
    set.pages.clear();
}

FontPage* font_page_find(FontPageSet& set, const void* font) {
    auto it = set.pages.find(font);
    return it == set.pages.end() ? nullptr : &it->second;
}

FontPage& font_page_ensure(FontPageSet& set, const void* font) {
    auto it = set.pages.find(font);
    if (it != set.pages.end()) return it->second;
    FontPage page;
    page.font = font;
    page.w = kFontPageWidth;
    page.used_h = 1;
    page.max_h = set.max_h ? set.max_h : kFontPageMaxHeight;
    page.next_y = kFontPagePadding;
    page.rgba.assign((size_t)page.w * page.used_h * 4u, 0);
    return set.pages.emplace(font, std::move(page)).first->second;
}

uint64_t font_page_glyph_key(float size, int ax, int ay) {
    const uint32_t sq = (uint32_t)std::llround((double)(size > 0.0F ? size : 16.0F));
    return ((uint64_t)sq << 40) | ((uint64_t)(uint32_t)ax << 20) | (uint64_t)(uint32_t)ay;
}

FontPageGlyphPos* font_page_lookup(FontPage& page, float size, int ax, int ay) {
    auto it = page.glyphs.find(font_page_glyph_key(size, ax, ay));
    return it == page.glyphs.end() ? nullptr : &it->second;
}

void font_page_forget_size(FontPage& page, uint32_t size_q) {
    for (auto it = page.glyphs.begin(); it != page.glyphs.end();) {
        if (((it->first >> 40) & 0xFFFFFFull) == (uint64_t)size_q) it = page.glyphs.erase(it);
        else ++it;
    }
}

bool font_page_add_glyph(FontPage& page, uint32_t size_q, const uint8_t* src_rgba,
                         uint32_t src_w, uint32_t src_h, int ax, int ay, int gw, int gh,
                         uint32_t* out_x, uint32_t* out_y) {
    if (!src_rgba || gw <= 0 || gh <= 0 || ax < 0 || ay < 0) return false;
    if ((uint64_t)(uint32_t)ax + (uint64_t)(uint32_t)gw > src_w) return false;
    if ((uint64_t)(uint32_t)ay + (uint64_t)(uint32_t)gh > src_h) return false;
    const uint32_t pad = kFontPagePadding;
    const uint32_t gw_u = (uint32_t)gw;
    const uint32_t gh_u = (uint32_t)gh;

    auto sit = page.shelves.find(size_q);
    FontPageShelf* shelf = sit == page.shelves.end() ? nullptr : &sit->second;
    bool new_row = shelf == nullptr;
    if (shelf) {
        if (gh_u + pad * 2u > shelf->row_h) new_row = true;              /* row too short for this glyph */
        else if (shelf->x + gw_u + pad > page.w) new_row = true;          /* current row full */
    }
    if (new_row) {
        const uint32_t y = page.next_y;
        const uint32_t row_h = row_height_for(size_q, gh);
        if ((uint64_t)y + row_h + pad > page.max_h) return false;         /* page full -> fallback */
        const uint32_t need_h = y + row_h + pad;
        if (need_h > page.used_h) {
            page.rgba.resize((size_t)page.w * need_h * 4u, 0);
            page.used_h = need_h;
        }
        FontPageShelf fresh;
        fresh.size_q = size_q;
        fresh.x = pad;
        fresh.y = y;
        fresh.row_h = row_h;
        auto ins = page.shelves.insert_or_assign(size_q, fresh);
        shelf = &ins.first->second;                                       /* re-fetch after possible rehash */
        page.next_y = y + row_h + pad;
    }
    const uint32_t x = shelf->x;
    const uint32_t y = shelf->y;
    if (x + gw_u + pad > page.w || (uint64_t)y + gh_u + pad > page.max_h) return false;
    if ((uint64_t)y + gh_u > page.used_h) {
        page.rgba.resize((size_t)page.w * (size_t)(y + gh_u) * 4u, 0);
        page.used_h = y + gh_u;
    }
    for (uint32_t row = 0; row < gh_u; ++row) {
        const uint8_t* sp = src_rgba + (((size_t)ay + row) * (size_t)src_w + (size_t)ax) * 4u;
        uint8_t* dp = page.rgba.data() + (((size_t)(y + row) * (size_t)page.w) + x) * 4u;
        std::memcpy(dp, sp, (size_t)gw_u * 4u);
    }
    shelf->x = x + gw_u + pad;
    ++page.revision;
    if (out_x) *out_x = x;
    if (out_y) *out_y = y;
    return true;
}

uint64_t font_page_memory_bytes(const void* engine) {
    auto it = g_font_page_sets.find(engine);
    if (it == g_font_page_sets.end()) return 0;
    uint64_t n = 0;
    for (const auto& kv : it->second.pages) {
        const FontPage& p = kv.second;
        n += (uint64_t)p.rgba.capacity();
        n += (uint64_t)p.glyphs.size() * (sizeof(uint64_t) + sizeof(FontPageGlyphPos) + 16u);
        n += (uint64_t)p.shelves.size() * (sizeof(uint32_t) + sizeof(FontPageShelf) + 16u);
    }
    return n;
}

}  // namespace maque::rt
