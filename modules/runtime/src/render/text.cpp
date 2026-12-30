/* 文本渲染：排版 → 字形图元（docs/17/18；字号/对齐/换行/装饰/富文本）
 *
 * 从 runtime.cpp 拆出（plans/25 第 1 阶段 S7，纯搬运）：实现与顺序不变。 */
#include "../runtime_engine.h"
#include "font_page.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace maque::rt {

namespace {

/* Shared font page (R1): per-size atlases are mirrored into one runtime-owned page per
 * font. All glyph pixels are copied verbatim from mq_font_atlas and the text module
 * still owns rasterization/layout; this is only a texture-state coalescing cache. */

uint32_t font_order_index(const Engine& eng, const mq_font* f) {
    for (size_t i = 0; i < eng.fonts.size(); ++i)
        if (eng.fonts[i].font == f) return (uint32_t)i;
    return 0xFFFFFFFFu;
}

void log_font_page_disabled_once(FontPageSet& set) {
    if (set.enabled || set.disabled_warned) return;
    set.disabled_warned = true;
    std::print("runtime: font page disabled (MAQUE_FONT_PAGE=0); using per-size font textures\n");
}

/* Create (or rebuild after page growth/generation change) the single GPU page texture.
 * Page pixels are produced after all pending labels have been laid out, so UVs at
 * text_flush always refer to these final dimensions. */
int ensure_font_page_texture(Engine& eng, FontPage& page) {
    if (!eng.rapi || !eng.rself) return -1;
    const uint32_t h = page.used_h ? page.used_h : 1u;
    if (page.texture >= 0 && page.tex_revision == page.revision &&
        page.tex_w == page.w && page.tex_h == h)
        return page.texture;
    if (page.rgba.size() < (size_t)page.w * (size_t)h * 4u) return -1;
    const int tex = eng.rapi->create_texture(eng.rself, page.rgba.data(),
                                              (int32_t)page.w, (int32_t)h);
    if (tex < 0) return -1;
    if (page.texture >= 0) eng.retired_textures.push_back(page.texture);
    page.texture = tex;
    page.tex_w = page.w;
    page.tex_h = h;
    page.tex_revision = page.revision;
    return tex;
}

/* Copy newly appended glyphs of one (font, rounded ppem) into the shared page.
 * The text-module Atlas is append-only: earlier glyphs never move, so the runtime
 * map (font, size, source ax/ay) -> page (x,y) stays valid across atlas growth. */
bool sync_font_page_size(FontPage& page, const mq_font* font, float size) {
    if (!font) return false;
    const float sz = size > 0.0F ? size : 16.0F;
    const uint32_t size_q = (uint32_t)std::llround((double)sz);
    FontPageSizeSync& ss = page.sync[size_q];
    if (ss.overflow) return false;
    mq_font* mf = const_cast<mq_font*>(font);
    const uint32_t count = mq_font_glyph_count(mf, sz);
    if (count < ss.copied) {                       /* defensive: atlas shrank/rebuilt */
        font_page_forget_size(page, size_q);
        ss.copied = 0;
    }
    if (count <= ss.copied) {
        ss.generation = mq_font_atlas_generation(mf, sz);
        return true;
    }
    uint32_t aw = 0, ah = 0;
    const int r0 = mq_font_atlas(mf, sz, nullptr, 0, &aw, &ah);
    if ((r0 != MQ_TEXT_ERR_CAP && r0 != MQ_TEXT_OK) || aw == 0 || ah == 0) return false;
    std::vector<uint8_t> rgba((size_t)aw * (size_t)ah * 4u);
    if (mq_font_atlas(mf, sz, rgba.data(), rgba.size(), &aw, &ah) != MQ_TEXT_OK) return false;

    for (uint32_t i = ss.copied; i < count; ++i) {
        mq_text_glyph g{};
        if (mq_font_glyph_at(mf, sz, i, &g) != MQ_TEXT_OK) return false;
        if (g.w <= 0.0F || g.h <= 0.0F) { ss.copied = i + 1; continue; }
        const int gw = (int)std::llround((double)g.w);
        const int gh = (int)std::llround((double)g.h);
        uint32_t px = 0, py = 0;
        if (!font_page_add_glyph(page, size_q, rgba.data(), aw, ah,
                                 g.ax, g.ay, gw, gh, &px, &py)) {
            ss.overflow = true;                     /* this size uses per-size textures from now on */
            if (!page.overflow_warned) {
                page.overflow_warned = true;
                std::print(stderr,
                           "runtime: shared font page full at size {:.1f} (page {}x{} of {}); "
                           "using per-size textures\n",
                           (double)sz, page.w, page.used_h, page.max_h);
            }
            return false;
        }
        page.glyphs[font_page_glyph_key(sz, g.ax, g.ay)] = FontPageGlyphPos{ px, py };
        ss.copied = i + 1;
    }
    ss.generation = mq_font_atlas_generation(mf, sz);
    return true;
}

/* Inspector compatibility (Font.info/glyphs/atlas): keep one FontAtlas metadata entry
 * per page-handled size. The text module still owns the per-size glyph list and RGBA,
 * so Font.glyphs/Font.atlas keep working unchanged; only `texture/w/h` describe the
 * shared page. If the size also needs a real per-size texture (overflow fallback),
 * demote the metadata entry so glyph_texture() manages it normally. */
void update_font_page_meta(Engine& eng, const mq_font* font, float size, const FontPage& page) {
    if (!font) return;
    const uint32_t gen = mq_font_atlas_generation(const_cast<mq_font*>(font), size);
    for (auto& a : eng.font_atlases) {
        if (a.font != font || a.size != size) continue;
        if (a.page_shared) {
            a.texture = page.texture;
            a.w = page.tex_w;
            a.h = page.tex_h;
            a.generation = gen;
        }
        return;                       /* existing old-path entry wins; do not duplicate the size */
    }
    eng.font_atlases.push_back(FontAtlas{ font, size, page.texture, page.tex_w, page.tex_h, gen, true });
}

void demote_font_page_meta(Engine& eng, const mq_font* font, float size) {
    for (auto& a : eng.font_atlases) {
        if (a.font != font || a.size != size || !a.page_shared) continue;
        a.page_shared = false;
        a.texture = -1;
        a.w = 0;
        a.h = 0;
        a.generation = 0;
        return;
    }
}

}

void Engine::text_setup() {
    if (font) return;
    /* Engine-scoped shared page state: a fresh engine (or a reused address) must not
     * inherit stale glyph mappings/texture ids from a previous run. */
    font_page_reset(this);
    {
        FontPageSet& fps = font_page_set_for(this);
        (void)font_page_parse_env(fps);
        log_font_page_disabled_once(fps);
    }
    if (!cfg.font.empty()) {
        font = mq_font_load_file(cfg.font.c_str());
        if (font) font_path = cfg.font;
    }
    /* 项目字体：scenes/fonts/ 下按文件名排序取第一个 .ttf。
     * 搜索根顺序 = 场景目录 → CWD（与组件级 font 字段的解析规则一致）。 */
    if (!font) {
        std::vector<std::filesystem::path> roots;
        if (!scn_dir.empty()) roots.emplace_back(std::filesystem::path(scn_dir) / "fonts");
        roots.emplace_back(std::filesystem::path("scenes") / "fonts");
        roots.emplace_back(std::filesystem::path("fonts"));
        for (const auto& dir : roots) {
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec)) continue;
            std::vector<std::filesystem::path> ttfs;
            for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                const auto& p = it->path();
                if (p.extension() == ".ttf" || p.extension() == ".otf") ttfs.push_back(p);
            }
            std::sort(ttfs.begin(), ttfs.end());          // 稳定：同目录多字体时取文件名最小者
            for (const auto& t : ttfs) {
                font = mq_font_load_file(t.string().c_str());
                if (font) { font_path = t.string(); break; }
            }
            if (font) break;
        }
    }
    if (!font) {
        static const char* kCandidates[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/lato/Lato-Medium.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/tuffy/tuffy_bold.ttf",
            /* Windows 常见系统字体（TTC 也可被 FreeType 打开） */
            "C:/Windows/Fonts/segoeui.ttf",
            "C:/Windows/Fonts/arial.ttf",
            "C:/Windows/Fonts/msyh.ttc",
#if defined(__ANDROID__)
            /* Android 没有 /usr/share；系统字体是唯一可直接交给 FreeType/ImGui 的 TTF/TTC。
             * 没有这条时 text_setup() 退到 builtin 5x7，debug_panel 会把 "(builtin 5x7)"
             * 当 TTF 传给 ImGui → AddFontFromFileTTF 断言（F2/F4 崩溃）。 */
            "/system/fonts/NotoSansCJK-Regular.ttc",
            "/system/fonts/NotoSansSC-Regular.otf",
            "/system/fonts/NotoSansCJK.ttc",
            "/system/fonts/DroidSansFallback.ttf",
            "/system/fonts/Roboto-Regular.ttf",
#endif
        };
        for (const char* c : kCandidates) {
            font = mq_font_load_file(c);
            if (font) { font_path = c; break; }
        }
    }
    if (!font) { font = mq_font_builtin(); font_path = "(builtin 5x7)"; }
    fonts.push_back({ font_path, font });
    std::print("runtime: text font '{}'\n", font_path);
}

/* RenderFactor 改变 → 字体图集的栅格化倍率（ss）变了。
 * 字形位图缓存按 (font,size) 存、不记录 raster_scale，必须整体丢弃重载；
 * 旧 GPU 纹理延迟一帧释放，避免本帧图元仍引用旧 id。 */
void Engine::invalidate_text_fonts() {
    {
        FontPageSet& fps = font_page_set_for(this);
        font_page_retire_textures(fps, retired_textures);
        font_page_reset(this);
    }
    for (auto& fe : fonts) if (fe.font) mq_font_destroy(fe.font);
    fonts.clear();
    font = nullptr;
    font_path.clear();
    for (auto& a : font_atlases) if (a.texture >= 0 && !a.page_shared) retired_textures.push_back(a.texture);
    font_atlases.clear();
    text_layout_cache.clear();
    pending_quads.clear();
}

/* 字体选择：标签的 font 字段（相对路径按 CWD 与场景目录解析）→ 缓存 */
mq_font* Engine::text_font_for(const std::string& path) {
    if (path.empty()) return font;
    /* 命中失败缓存（fe.font == nullptr）也直接返回默认字体，避免缺失字体每帧重复读盘并无限扩容 fonts。 */
    for (const auto& fe : fonts) if (fe.path == path) return fe.font ? fe.font : font;
    std::vector<std::string> tries = { path, scn_dir + "/" + path };
    for (const auto& t : tries) {
        if (mq_font* f = mq_font_load_file(t.c_str())) {
            fonts.push_back({ path, f });
            std::print("runtime: label font '{}'\n", t);
            return f;
        }
    }
    std::print(stderr, "runtime: label font '{}' not found (fallback: {})\n", path, font_path);
    fonts.push_back({ path, nullptr });
    return font;
}

/* 调试：导出图集为 PGM/PPM（MAQUE_TEXT_DUMP=<前缀>）——核查字形位图内容 */
static void dump_atlas(const char* prefix, float sz, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    const std::string path = std::string(prefix) + "_atlas_" + std::to_string((int)sz) + ".ppm";
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::print(f, "P6\n{} {}\n255\n", w, h);
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        const uint8_t a = rgba[i * 4 + 3];
        const uint8_t px[3] = { a, a, a };
        std::fwrite(px, 1, 3, f);
    }
    std::fclose(f);
    std::print("runtime: 图集已导出 {}\n", path);
}

/* 字形图集纹理：按 (字体, 字号) 缓存；图集增长（generation 变化）→ 重建纹理并释放旧的 */
int Engine::glyph_texture(const mq_font* f, float size) {
    const float sz = size > 0.0F ? size : 16.0F;
    if (!f || !rapi || !rself) return -1;
    const uint32_t gen = mq_font_atlas_generation(const_cast<mq_font*>(f), sz);
    for (auto& a : font_atlases) {
        if (a.font != f || a.size != sz || a.page_shared) continue;
        if (a.generation == gen && a.texture >= 0) return a.texture;      /* 未变化 → 复用 */
        uint32_t w = 0, h = 0;
        if (mq_font_atlas(const_cast<mq_font*>(f), sz, nullptr, 0, &w, &h) != MQ_TEXT_ERR_CAP) return a.texture;
        std::vector<uint8_t> rgba((size_t)w * h * 4);
        if (mq_font_atlas(const_cast<mq_font*>(f), sz, rgba.data(), rgba.size(), &w, &h) != MQ_TEXT_OK) return a.texture;
        const int tex = rapi->create_texture(rself, rgba.data(), (int32_t)w, (int32_t)h);
        if (tex < 0) return a.texture;
        if (!cfg.text_dump.empty()) dump_atlas(cfg.text_dump.c_str(), sz, rgba, w, h);
        if (a.texture >= 0) retired_textures.push_back(a.texture);      // 延迟释放（见成员注释）
        a.texture = tex; a.w = w; a.h = h; a.generation = gen;
        return tex;
    }
    uint32_t w = 0, h = 0;
    if (mq_font_atlas(const_cast<mq_font*>(f), sz, nullptr, 0, &w, &h) != MQ_TEXT_ERR_CAP) return -1;
    std::vector<uint8_t> rgba((size_t)w * h * 4);
    if (mq_font_atlas(const_cast<mq_font*>(f), sz, rgba.data(), rgba.size(), &w, &h) != MQ_TEXT_OK) return -1;
    if (!cfg.text_dump.empty()) dump_atlas(cfg.text_dump.c_str(), sz, rgba, w, h);
    const int tex = rapi->create_texture(rself, rgba.data(), (int32_t)w, (int32_t)h);
    if (tex < 0) return -1;
    font_atlases.push_back({ f, sz, tex, w, h, gen });
    return tex;
}

/* 文本提取（docs/13 §8：只读）：排版后逐字形提交 quad。
 * 支持 scn.Label（扁平字段）与 ui.TextLabel / ui.RichText（字段）。 */
void Engine::extract_text(Engine& eng, int idx, SceneNode& e, const mq_type_desc* d,
                          std::vector<mq_renderer_item>& out, float inherit_alpha,
                          const ClipSet& clip, int mask) {
    std::string text, font_path_comp;
    float size = 16.0F, r = 1, g = 1, b = 1, a = 1, max_w = 0, max_h = 0, line_spacing = 0;
    int align = 0, wrap = 0, overflow = 0;
    int base_z = 100;                                  /* 文字默认在 UI 图元（z=0）之上 */
    bool bold = false, italic = false;
    float ox = 0.0F, oy = 0.0F;
    float outline_size = 0.0F, orr = 0.0F, ogg = 0.0F, obb = 0.0F, oaa = 1.0F;
    float shx = 0.0F, shy = 0.0F, shr = 0.0F, shg = 0.0F, shb = 0.0F, sha = 0.0F;
    const uint8_t* tb = component_slot(e, d).data();
    if (const auto* l = as_component<scn::Label>(d, tb)) {
        text = l->text; font_path_comp = l->font;
        size = l->font_size; max_w = l->max_width; max_h = l->max_height;
        line_spacing = l->line_spacing;
        r = l->r; g = l->g; b = l->b; a = l->a;
        align = (int)l->align; wrap = (int)l->wrap; overflow = (int)l->overflow;
        bold = l->bold; italic = l->italic;
        outline_size = l->outline_size;
        orr = l->outline_r; ogg = l->outline_g; obb = l->outline_b; oaa = l->outline_a;
        shx = l->shadow_x; shy = l->shadow_y;
        shr = l->shadow_r; shg = l->shadow_g; shb = l->shadow_b; sha = l->shadow_a;
        ox = l->x; oy = l->y;
        base_z = 100 + l->z;                            /* scn.Label.z 参与排序（此前被忽略） */
    } else if (const auto* tl = as_component<ui::TextLabel>(d, tb)) {
        text = tl->text; size = tl->font_size; line_spacing = tl->line_spacing;
        r = tl->color.x; g = tl->color.y; b = tl->color.z; a = tl->color.w;
        align = (int)tl->align_h; wrap = (int)tl->wrap_mode;
        outline_size = tl->outline_size;
        orr = tl->outline_color.x; ogg = tl->outline_color.y;
        obb = tl->outline_color.z; oaa = tl->outline_color.w;
    } else if (const auto* rt = as_component<render::RichText>(d, tb)) {
        text = rt->text; size = rt->font_size; max_w = rt->max_width;
        line_spacing = rt->line_spacing;
        r = rt->color.r; g = rt->color.g; b = rt->color.b; a = rt->color.a;
        align = (int)rt->align_h; wrap = (int)rt->wrap_mode;
        outline_size = rt->outline_size;
        orr = rt->outline_color.r; ogg = rt->outline_color.g;
        obb = rt->outline_color.b; oaa = rt->outline_color.a;
        if (!rt->parse_tags) {
            std::string esc;
            for (char c : text) { if (c == '<') esc += "&lt;"; else esc.push_back(c); }
            text = esc;
        }
    } else {
        return;                                          // role 文本组件必须是三个内置类型之一
    }
    if (text.empty()) return;

    mq_text_style st{};
    st.struct_size = (uint32_t)sizeof st;
    st.font_size = size;
    /* 设备缩放：窗口像素 / 目标像素（HiDPI 时按设备字号栅格化 → 1:1 呈现，不做二次缩放） */
    /* 字形栅格化倍率 = **渲染目标像素 / 设计像素**（=1：目标就是设计分辨率）。
     * 注意不是画布的窗口缩放：窗口放大由 present 做（整倍 → 最近邻，保持锐利）；
     * 若按窗口缩放栅格化（如 3x 出 36px 字形），再画进 320x240 的目标就是**降采样 3 倍** →
     * 笔画丢失、文字发虚/乱码（曾如此）。超采样目标（目标 > 设计）时才 > 1。 */
    st.device_scale = eng.ss;   /* 设计单位 → 当前渲染目标像素，仅影响字形栅格化 */
    st.pixel_snap = 1;                                  /* pixel-perfect：字形对齐整数像素 */
    st.line_spacing = line_spacing;
    st.wrap = (uint32_t)(wrap < 0 ? 0 : wrap);
    st.align = (uint32_t)(align < 0 ? 0 : align);
    st.max_width = max_w;
    st.bold = bold ? 1 : 0;
    st.italic = italic ? 1 : 0;
    st.r = r; st.g = g; st.b = b; st.a = a * inherit_alpha;

    /* 字体：标签的 font 字段优先（相对路径按 CWD/场景目录解析），否则默认字体 */
    mq_font* label_font = eng.text_font_for(font_path_comp);
    /* 排版度量为**设计像素**（text 模块内部与窗口/渲染倍率无关）；inv 只用于把字形位图
     * 的设备像素尺寸换算回设计像素（位图分辨率随窗口变化，布局不变）。 */
    const float inv = st.device_scale > 0.0F ? 1.0F / st.device_scale : 1.0F;
    const float req_size = size;

    /* 高度限制 + Shrink：度量已是设计像素，直接与 max_h 比较。
     * 先试请求字号；装不下则**二分**找「能装下的最大字号」——高度随字号总体单调增
     * （字号变小 → 每行更宽、折行更少 → 高度下降），比单步比例缩放更接近恰好装下
     * （比例缩放会因折行数突变而过缩，文字小到看不清）。16 轮二分 = 0.0004px 精度。 */
    const bool shrink_mode = max_h > 0.0F && overflow == (int)ui::TextOverflow::Shrink;
    mq_text_metrics m{};
    uint32_t n = 0;
    std::vector<mq_text_glyph> local_glyphs;
    const std::vector<mq_text_glyph>* glyphs_ptr = &local_glyphs;
    Engine::TextCacheKey ckey{ label_font, text, req_size, max_w, max_h, line_spacing,
                               st.device_scale, st.r, st.g, st.b, st.a,
                               st.wrap, st.align, overflow, st.bold, st.italic };
    uint64_t chash = 1469598103934665603ull;
    auto hmix = [&](const void* p, size_t len) {
        const auto* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < len; ++i) { chash ^= b[i]; chash *= 1099511628211ull; }
    };
    hmix(&ckey.font, sizeof ckey.font);
    hmix(ckey.text.data(), ckey.text.size());
    hmix(&ckey.req_size, sizeof(float) * 9);
    hmix(&ckey.wrap, sizeof(uint32_t) * 2);
    hmix(&ckey.overflow, sizeof(int) * 3);

    auto cit = eng.text_layout_cache.find(chash);
    const bool cache_hit = (cit != eng.text_layout_cache.end() && cit->second.key == ckey);
    if (cache_hit) {
        cit->second.last_used = eng.frame;
        size = cit->second.final_size;
        st.font_size = size;
        m = cit->second.metrics;
        glyphs_ptr = &cit->second.glyphs;
        n = (uint32_t)cit->second.glyphs.size();
    } else {
        if (shrink_mode) {
            st.font_size = size;
            const bool ok0 = mq_text_measure(label_font, &st, text.c_str(), &m) == MQ_TEXT_OK;
            if (!ok0 || m.height > max_h + 0.01F) {
                float lo = 1.0F, hi = size;
                for (int it = 0; it < 16; ++it) {
                    const float mid = (lo + hi) * 0.5F;
                    st.font_size = mid;
                    if (mq_text_measure(label_font, &st, text.c_str(), &m) != MQ_TEXT_OK) break;
                    if (m.height <= max_h + 0.01F) lo = mid; else hi = mid;
                }
                size = std::floor(lo * 100.0F) / 100.0F;
                if (size < 1.0F) size = 1.0F;
            }
        }
        st.font_size = size;
        /* 单次 layout 即可同时得到 metrics 与全部字形，避免同帧 measure+layout 做两遍 HarfBuzz shaping。 */
        local_glyphs.resize(std::max<size_t>(text.size() + 16, 64));
        int lrc = mq_text_layout(label_font, &st, text.c_str(), local_glyphs.data(),
                                 (uint32_t)local_glyphs.size(), &n, &m);
        if (lrc == MQ_TEXT_OK && m.glyph_count > local_glyphs.size()) {
            local_glyphs.resize(m.glyph_count);
            lrc = mq_text_layout(label_font, &st, text.c_str(), local_glyphs.data(),
                                 (uint32_t)local_glyphs.size(), &n, &m);
        }
        if (lrc != MQ_TEXT_OK) return;
        local_glyphs.resize(n);
        if (eng.text_layout_cache.size() >= 512) eng.text_layout_cache.clear();
        auto& slot = eng.text_layout_cache[chash];
        slot.key = std::move(ckey);
        slot.final_size = size;
        slot.metrics = m;
        slot.glyphs = local_glyphs;
        slot.last_used = eng.frame;
        glyphs_ptr = &slot.glyphs;
        if (eng.cfg.trace_text)
            std::print("[text] id={} type={} len={} size={:.1f}(req {:.1f}) maxw={:.0f} maxh={:.0f} overflow={} wrap={} glyphs={} lines={}\n",
                       idx, d->name, text.size(), st.font_size, req_size, max_w, max_h, overflow, st.wrap, n, m.line_count);
    }
    const auto& glyphs = *glyphs_ptr;
    /* 度量写回：text 模块现在直接返回**设计像素**度量（与窗口/渲染倍率无关）。
     * 宽度/高度限制时夹到限制值（Clip 语义：盒子就是限制尺寸；Shrink 时通常已装下）。 */
    const float measured_w = m.width, measured_h = m.height;
    const float shown_w = max_w > 0.0F ? std::min(measured_w, max_w) : measured_w;
    const float shown_h = max_h > 0.0F ? std::min(measured_h, max_h) : measured_h;
    if (auto* l = as_component_mut<scn::Label>(d, component_slot(e, d).data())) {
        l->text_w = shown_w; l->text_h = shown_h;
        l->line_count = (int32_t)m.line_count;
        l->fit_font_size = shrink_mode ? st.font_size : 0.0F;
    } else if (auto* tl = as_component_mut<ui::TextLabel>(d, component_slot(e, d).data())) {
        tl->text_size = math::Vec2{ shown_w, shown_h };
    } else if (auto* rt = as_component_mut<render::RichText>(d, component_slot(e, d).data())) {
        rt->content_size = math::Vec2{ shown_w, shown_h };
        rt->line_count = (int32_t)m.line_count;
    }

    /* 锚点：scn.Label 的 x/y 为左上角偏移；ui.* 以节点位置为左上角 */

    /* 节点旋转（node_set_angle + 父链累积）：轴心 = **节点位置**（与 Sprite 一致，
     * x/y 偏移只做平移）。世界 y 向上、屏幕 y 向下 → 取负；旋转量同时作用于字形位置与
     * 字形自身朝向（整块文本刚体旋转）。angle=0 时 cos=1/sin=0 精确，走旧路径逐字节不变。 */
    float node_angle = 0.0F, node_scale = 1.0F, node_opacity = 1.0F;
    accumulate_node_attrs(eng, idx, node_angle, node_scale, node_opacity);
    (void)node_opacity;
    const float sc = node_scale > 0.0F ? node_scale : 1.0F;
    const float rot = -node_angle * 3.14159265358979323846F / 180.0F;
    const float rot_cs = std::cos(rot), rot_sn = std::sin(rot);
    const bool rotated = rot_sn != 0.0F || rot_cs != 1.0F;
    const float pivot_x = e.world_x;
    const float pivot_y = (float)eng.H - e.world_y;
    /* 阶段 1：只收集（纹理与 UV 留到 text_flush，按**最终**图集计算）。
     * 每个字形按 阴影 → 描边 → 字形本体 的顺序入队（同 z，靠原始下标稳定排序）。 */
    const float base_a = st.a;                          /* 组件 alpha × 继承 alpha */
    auto push_quad = [&](const mq_text_glyph& gl, float dx, float dy,
                         float cr, float cg, float cb, float ca, int zi) {
        if (gl.w <= 0.0F || gl.h <= 0.0F) return;
        /* x0/y0 已是**设计像素**（text 模块布局空间）；只有字形位图 w/h 是设备像素
         * （按渲染倍率栅格化），换算回设计像素后落位 —— 布局与窗口大小无关。 */
        const float half_w = gl.w * 0.5F * inv * sc, half_h = gl.h * 0.5F * inv * sc;
        PendingQuad q{};
        q.font = label_font; q.size = gl.device_size;
        q.mask = mask;
        q.ax = gl.ax; q.ay = gl.ay;
        q.tw = (int)gl.w; q.th = (int)gl.h;
        q.cp = gl.codepoint;
        /* 锚点 = 位图左上角 (x0,y0)；排版 y 向下、屏幕 y 向下 → 基准翻转后相加 */
        const float lx = (ox + gl.x0 + dx) * sc + half_w;
        const float ly = (-oy + gl.y0 + dy) * sc + half_h;
        q.x = pivot_x + (rotated ? lx * rot_cs - ly * rot_sn : lx);
        q.y = pivot_y + (rotated ? lx * rot_sn + ly * rot_cs : ly);
        q.rotation = rot;
        q.snap = rotated ? 0 : 1;                        /* 旋转后不能再按轴对齐左上角吸附 */
        q.half_w = half_w; q.half_h = half_h;
        q.r = cr; q.g = cg; q.b = cb; q.a = ca;
        q.z = base_z + zi;
        /* 裁剪：reverse Mask/ListView 可能给出多个互不重叠的可见矩形 → 同一字形按矩形各推一份。
         * 先做可见性剔除：ListView 里滚出视口的行不再提交任何字形（scissor 只负责边缘硬切）。 */
        if (clip.active) {
            if (clip.rects.empty()) return;
            const float ex = q.half_w + q.half_h;              // 旋转保守包围盒
            bool visible = false;
            for (const ClipRect& r : clip.rects) {
                const float cx0 = r.x0, cy0 = (float)eng.H - r.y1;
                const float cx1 = r.x1, cy1 = (float)eng.H - r.y0;
                if (q.x - ex < cx1 && q.x + ex > cx0 && q.y - ex < cy1 && q.y + ex > cy0) {
                    visible = true; break;
                }
            }
            if (!visible) return;
            for (const ClipRect& r : clip.rects) {
                const float cx0 = r.x0, cy0 = (float)eng.H - r.y1;
                const float cx1 = r.x1, cy1 = (float)eng.H - r.y0;
                if (q.x + ex <= cx0 || q.x - ex >= cx1 || q.y + ex <= cy0 || q.y - ex >= cy1) continue;
                PendingQuad qc = q;
                qc.clip_x = r.x0;
                qc.clip_y = (float)eng.H - r.y1;
                qc.clip_w = r.x1 - r.x0;
                qc.clip_h = r.y1 - r.y0;
                eng.pending_quads.push_back(qc);
            }
        } else {
            eng.pending_quads.push_back(q);
        }
    };
    /* 描边：8 方向 × rings 环（ring 半径按 outline_size 均分；上限 8 环防止极端参数爆量）。
     * 用同一字形位图多次偏移绘制（描边色只取 alpha），确定性且与图集无关。 */
    const int outline_rings = outline_size > 0.0F
        ? std::clamp((int)std::ceil(outline_size), 1, 8) : 0;
    const bool has_shadow = sha > 0.0F && (shx != 0.0F || shy != 0.0F);
    for (uint32_t i = 0; i < n; ++i) {
        const mq_text_glyph& gl = glyphs[i];
        if (gl.w <= 0.0F || gl.h <= 0.0F) continue;
        /* 裁剪（设计像素）：
         *   · wrap=None + max_width：按宽度限制裁剪（文档语义：盒子就是限制尺寸）；
         *   · wrap=Word/Char：折行已由排版保证不越界；呈现用设备整数 advance 累计，
         *     可能比设计宽度多出 <1 设备像素 —— 不能逐字形裁掉，否则窗口非整数倍缩放时
         *     行尾字形会被误剪。高度超出 max_height 仍然整字形裁剪（Clip 语义）。 */
        const float gx = gl.x0, gy = gl.y0, gw = gl.w * inv, gh = gl.h * inv;
        if (max_w > 0.0F && wrap == 0 && gx + gw > max_w + 1.0F) continue;
        if (max_h > 0.0F && gy + gh > max_h + 0.5F) continue;
        if (has_shadow) push_quad(gl, shx, shy, shr, shg, shb, sha * base_a, (int)i);
        if (outline_rings > 0) {
            const float oa = std::clamp(oaa * base_a, 0.0F, 1.0F);
            for (int rr = 1; rr <= outline_rings; ++rr) {
                const float rad = outline_size * (float)rr / (float)outline_rings;
                for (int k = 0; k < 8; ++k) {
                    constexpr float kPi4 = 0.7853981633974483F;
                    const float ang = kPi4 * (float)k;
                    push_quad(gl, std::cos(ang) * rad, std::sin(ang) * rad, orr, ogg, obb, oa, (int)i);
                }
            }
        }
        push_quad(gl, 0.0F, 0.0F, gl.r, gl.g, gl.b, gl.a, (int)i);
    }
}

/* 阶段 2：刷新图集纹理（按最终尺寸）→ 计算 UV → 提交图元。
 * 必须在**所有**标签排版完成后调用（否则 UV 指向的图集尺寸会过期）。 */
void Engine::text_flush(std::vector<mq_renderer_item>& out) {
    if (pending_quads.empty()) return;
    FontPageSet& fps = font_page_set_for(this);
    const bool page_enabled = font_page_parse_env(fps);
    log_font_page_disabled_once(fps);
    struct PageKey { const mq_font* font; float size; uint32_t order; };
    std::vector<PageKey> page_keys;

    /* 共享字形页阶段 1：按 (字体注册顺序, 字号) 的确定顺序同步新增字形。
     * 必须先把本帧所有待提交字号的新字形都复制进页，再创建/重建页纹理并算 UV，
     * 否则先处理的字体会引用旧页高 → UV 过期。 */
    if (page_enabled) {
        page_keys.reserve(16);
        for (const PendingQuad& q : pending_quads) {
            if (!q.font) continue;
            page_keys.push_back({ q.font, q.size, font_order_index(*this, q.font) });
        }
        std::sort(page_keys.begin(), page_keys.end(), [](const PageKey& a, const PageKey& b) {
            if (a.order != b.order) return a.order < b.order;
            if (a.size != b.size) return a.size < b.size;
            return false;
        });
        page_keys.erase(std::unique(page_keys.begin(), page_keys.end(), [](const PageKey& a, const PageKey& b) {
            return a.font == b.font && a.size == b.size;
        }), page_keys.end());
        for (const PageKey& k : page_keys) {
            FontPage& page = font_page_ensure(fps, k.font);
            (void)sync_font_page_size(page, k.font, k.size);
        }
    }

    /* 阶段 2：能映射到共享页的字形走页纹理；其余（MAQUE_FONT_PAGE=0、页满、同步失败、
     * 或页建立前就已缓存的极端情况）逐字形回退到旧的 (字体,字号) 纹理 → 不丢字。 */
    for (const PendingQuad& q : pending_quads) {
        int tex = -1;
        uint32_t aw = 1, ah = 1;
        int ux = q.ax, uy = q.ay;
        bool mapped = false;
        if (page_enabled) {
            if (FontPage* page = font_page_find(fps, q.font)) {
                if (const FontPageGlyphPos* loc = font_page_lookup(*page, q.size, q.ax, q.ay)) {
                    const int ptex = ensure_font_page_texture(*this, *page);
                    if (ptex >= 0) {
                        tex = ptex;
                        aw = page->tex_w ? page->tex_w : 1;
                        ah = page->tex_h ? page->tex_h : 1;
                        ux = (int)loc->x;
                        uy = (int)loc->y;
                        mapped = true;
                    }
                }
            }
        }
        if (!mapped) {
            demote_font_page_meta(*this, q.font, q.size);   /* overflow fallback: register real atlas entry */
            tex = glyph_texture(q.font, q.size);
            if (tex < 0) continue;
            /* 取该 (字体,字号) 的图集尺寸（= 纹理尺寸）→ 按最终尺寸换算 UV */
            for (const auto& a : font_atlases)
                if (a.font == q.font && a.size == q.size) { aw = a.w ? a.w : 1; ah = a.h ? a.h : 1; break; }
        }
        mq_renderer_item it{};
        it.x = q.x; it.y = q.y;
        it.half_w = q.half_w; it.half_h = q.half_h;
        it.size = q.half_w > q.half_h ? q.half_w : q.half_h;   /* 兼容字段 */
        it.filter = 1;                                          /* 1 纹素 = 1 像素 */
        it.rotation = q.rotation;
        it.snap = q.snap;                                       /* 未旋转 → 左上角吸附整数像素 */
        it.r = q.r; it.g = q.g; it.b = q.b; it.a = q.a;
        it.texture = tex;
        it.uv0 = (float)ux / (float)aw;
        it.uv1 = (float)uy / (float)ah;
        it.uv2 = (float)(ux + q.tw) / (float)aw;
        it.uv3 = (float)(uy + q.th) / (float)ah;
        it.layer = 1; it.z = q.z;
        it.clip_x = q.clip_x; it.clip_y = q.clip_y;
        it.clip_w = q.clip_w; it.clip_h = q.clip_h;
        it.mask = q.mask;
        out.push_back(it);
    }
    if (page_enabled) {
        for (const PageKey& k : page_keys) {
            FontPage* page = font_page_find(fps, k.font);
            if (page) update_font_page_meta(*this, k.font, k.size, *page);
        }
    }
    int traced = 0;
    if (cfg.trace_text) {
      for (const PendingQuad& tq : pending_quads) {
        if (tq.tw <= 0 || traced >= 80) continue;
        ++traced;
        uint32_t tw_ = 1, th_ = 1;
        int ax_ = tq.ax, ay_ = tq.ay;
        bool mapped_trace = false;
        if (page_enabled) {
            if (FontPage* p = font_page_find(fps, tq.font)) {
                if (const FontPageGlyphPos* l = font_page_lookup(*p, tq.size, tq.ax, tq.ay)) {
                    mapped_trace = true;
                    tw_ = p->tex_w; th_ = p->tex_h;
                    ax_ = (int)l->x; ay_ = (int)l->y;
                }
            }
        }
        if (!mapped_trace)
            for (const auto& fa : font_atlases)
                if (fa.font == tq.font && fa.size == tq.size) { tw_ = fa.w; th_ = fa.h; break; }
        /* 纹理实际尺寸 vs 图集当前尺寸：不一致 → UV 会指向纹理之外（表现为字形错乱） */
        uint32_t aw_now = 0, ah_now = 0;
        mq_font_atlas(const_cast<mq_font*>(tq.font), tq.size, nullptr, 0, &aw_now, &ah_now);
        std::print("[text]   quad U+{:04X} 纹理={}x{} 图集现={}x{} texel=({},{}) {}x{} uv=({:.4f},{:.4f},{:.4f},{:.4f})\n",
                   tq.cp, tw_, th_, aw_now, ah_now, ax_, ay_, tq.tw, tq.th,
                   (double)ax_ / tw_, (double)ay_ / th_,
                   (double)(ax_ + tq.tw) / tw_, (double)(ay_ + tq.th) / th_);
      }
    }
    if (cfg.trace_text) {
        const PendingQuad& q0 = pending_quads.front();
        uint32_t aw0 = 1, ah0 = 1;
        int ax0 = q0.ax, ay0 = q0.ay;
        bool mapped0 = false;
        if (page_enabled) {
            if (FontPage* p = font_page_find(fps, q0.font)) {
                if (const FontPageGlyphPos* l = font_page_lookup(*p, q0.size, q0.ax, q0.ay)) {
                    mapped0 = true;
                    aw0 = p->tex_w; ah0 = p->tex_h;
                    ax0 = (int)l->x; ay0 = (int)l->y;
                }
            }
        }
        if (!mapped0)
            for (const auto& a : font_atlases)
                if (a.font == q0.font && a.size == q0.size) { aw0 = a.w; ah0 = a.h; break; }
        std::print("[text]   flush {} quad(s) 图集={}x{} 首个 texel=({},{}) {}x{} → uv=({:.4f},{:.4f},{:.4f},{:.4f})\n",
                   pending_quads.size(), aw0, ah0, ax0, ay0, q0.tw, q0.th,
                   (double)ax0 / aw0, (double)ay0 / ah0,
                   (double)(ax0 + q0.tw) / aw0, (double)(ay0 + q0.th) / ah0);
        const uint64_t page_bytes = font_page_memory_bytes(this);
        if (page_bytes) std::print("[text]   shared font page cpu_bytes={}\n", page_bytes);
    }
    pending_quads.clear();
}


/* 读模拟器场景：先 VFS（资产路径，'/' 前缀兼容），失败再按宿主文件路径读（开发/CI 便利）。
 * 场景文件是**开发工具输入**而非游戏资产，因此允许宿主路径（docs/19）。 */
bool read_sim_scenario(mq_vfs* vfs, const char* path, std::string& out) {
    if (!path || !*path) return false;
    void* data = nullptr; size_t n = 0;
    std::string vp = path;
    if (vp[0] != '/') vp = "/" + vp;
    if (vfs && mq_vfs_read(vfs, vp.c_str(), &data, &n) == MQ_VFS_OK) {
        out.assign((const char*)data, n);
        mq_vfs_free(data);
        return true;
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return !out.empty();
}

}  // namespace maque::rt
