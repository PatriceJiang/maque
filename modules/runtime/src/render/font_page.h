/* Runtime-owned shared font page (R1): mirror per-size text-module atlases into one
 * 1024x4096 RGBA8 page per font, so every glyph quad of that font shares one texture
 * state and the UiBatcher can merge all sizes into one batch.
 *
 * This file only owns the CPU packing bookkeeping. The runtime (render/text.cpp)
 * fetches the per-size atlas pixels/glyph list through the existing text ABI, copies
 * each glyph rect verbatim, and creates/retires the GPU page texture.
 *
 * Design constraints:
 *   · append-only shelves, 1px pad, deterministic (size, glyph) order;
 *   · glyph bitmaps are copied byte-for-byte and sampled with nearest filtering;
 *   · a size that cannot fit on the page is marked overflow -> the runtime keeps
 *     using the old per-size texture for its not-yet-mapped glyphs (no dropped glyphs);
 *   · page state is keyed by Engine* inside the runtime module (no global mutable
 *     state in the text module; the engine lifecycle resets this map).
 */
#pragma once

#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace maque::rt {

inline constexpr uint32_t kFontPageWidth = 1024;
inline constexpr uint32_t kFontPageMaxHeight = 4096;
inline constexpr uint32_t kFontPagePadding = 1;

struct FontPageGlyphPos {
    uint32_t x = 0;
    uint32_t y = 0;
};

/* Current row of one rounded raster size. */
struct FontPageShelf {
    uint32_t size_q = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t row_h = 0;
};

struct FontPageSizeSync {
    uint32_t copied = 0;        /* glyph entries of the text-module atlas already inspected */
    uint32_t generation = 0;    /* last observed mq_font_atlas_generation */
    bool overflow = false;      /* page full: stop copying this size; fall back to old path */
};

struct FontPage {
    const void* font = nullptr;
    std::vector<uint8_t> rgba;  /* page.w x used_h RGBA8; row-major, zero-filled transparent */
    uint32_t w = kFontPageWidth;
    uint32_t used_h = 1;
    uint32_t max_h = kFontPageMaxHeight;
    uint32_t revision = 0;      /* +1 whenever page pixels change (maps to texture rebuild) */
    int32_t texture = -1;       /* GPU texture id (runtime-owned) */
    uint32_t tex_w = 0;
    uint32_t tex_h = 0;
    uint32_t tex_revision = 0;
    uint32_t next_y = kFontPagePadding;
    std::unordered_map<uint32_t, FontPageShelf> shelves;      /* key = rounded size */
    std::unordered_map<uint64_t, FontPageGlyphPos> glyphs;    /* key = (size_q, ax, ay) */
    std::unordered_map<uint32_t, FontPageSizeSync> sync;      /* key = rounded size */
    bool overflow_warned = false;
};

struct FontPageSet {
    bool env_parsed = false;
    bool enabled = true;
    bool disabled_warned = false;
    uint32_t max_h = kFontPageMaxHeight;     /* MAQUE_FONT_PAGE_H override (debug/fallback tests) */
    std::map<const void*, FontPage> pages;   /* key = mq_font* (node-stable references) */
};

/* Engine-keyed state. font_page_set_for() parses MAQUE_FONT_PAGE exactly once
 * (default on; 0/off/false/no disables the shared page). */
FontPageSet& font_page_set_for(const void* engine);
void font_page_reset(const void* engine);
bool font_page_parse_env(FontPageSet& set);

/* Move page texture ids into `retired` (caller frees them next frame), then clear pages. */
void font_page_retire_textures(FontPageSet& set, std::vector<int>& retired);

FontPage* font_page_find(FontPageSet& set, const void* font);
FontPage& font_page_ensure(FontPageSet& set, const void* font);

/* Mapping/trace helpers. Source coords are in the per-size atlas; (size, ax, ay) is unique. */
uint64_t font_page_glyph_key(float size, int ax, int ay);
FontPageGlyphPos* font_page_lookup(FontPage& page, float size, int ax, int ay);
void font_page_forget_size(FontPage& page, uint32_t size_q);

/* Pack one glyph rect into the page, copying RGBA pixels exactly from src_rgba.
 * Returns false without touching page state when the page would exceed max_h.
 * New rows are appended at page.next_y; one shelf row per rounded size. */
bool font_page_add_glyph(FontPage& page, uint32_t size_q, const uint8_t* src_rgba,
                         uint32_t src_w, uint32_t src_h, int ax, int ay, int gw, int gh,
                         uint32_t* out_x, uint32_t* out_y);

/* Approximate CPU bytes held by the shared pages of an engine (diagnostics/memory accounting). */
uint64_t font_page_memory_bytes(const void* engine);

}  // namespace maque::rt
