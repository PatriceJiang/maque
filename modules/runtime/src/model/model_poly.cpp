#include "model_poly.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace maque::rt::mdl {
namespace {

bool same2(const Vec2& a, const Vec2& b, float eps) {
    return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps;
}

float orient2(const Vec2& a, const Vec2& b, const Vec2& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool on_segment2(const Vec2& a, const Vec2& b, const Vec2& p, float eps) {
    return p.x >= std::min(a.x, b.x) - eps && p.x <= std::max(a.x, b.x) + eps &&
           p.y >= std::min(a.y, b.y) - eps && p.y <= std::max(a.y, b.y) + eps;
}

/* 闭区间线段相交（含端点接触/共线重叠）：桥接可见性用它做保守拒绝。 */
bool segments_intersect2(const Vec2& a, const Vec2& b, const Vec2& c, const Vec2& d, float eps) {
    const float o1 = orient2(a, b, c);
    const float o2 = orient2(a, b, d);
    const float o3 = orient2(c, d, a);
    const float o4 = orient2(c, d, b);
    if (((o1 > eps && o2 < -eps) || (o1 < -eps && o2 > eps)) &&
        ((o3 > eps && o4 < -eps) || (o3 < -eps && o4 > eps))) {
        return true;
    }
    if (std::fabs(o1) <= eps && on_segment2(a, b, c, eps)) return true;
    if (std::fabs(o2) <= eps && on_segment2(a, b, d, eps)) return true;
    if (std::fabs(o3) <= eps && on_segment2(c, d, a, eps)) return true;
    if (std::fabs(o4) <= eps && on_segment2(c, d, b, eps)) return true;
    return false;
}

bool point_in_loop(const Vec2& p, const std::vector<Vec2>& loop, float eps) {
    bool inside = false;
    const size_t n = loop.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const Vec2& a = loop[i];
        const Vec2& b = loop[j];
        if (std::fabs(orient2(a, b, p)) <= eps && on_segment2(a, b, p, eps)) return true;
        const bool crosses = ((a.y > p.y) != (b.y > p.y));
        if (crosses) {
            const float x = a.x + (b.x - a.x) * (p.y - a.y) / (b.y - a.y);
            if (x > p.x) inside = !inside;
        }
    }
    return inside;
}

bool point_in_triangle(const Vec2& p, const Vec2& a, const Vec2& b, const Vec2& c, float eps) {
    const float d1 = orient2(a, b, p);
    const float d2 = orient2(b, c, p);
    const float d3 = orient2(c, a, p);
    return d1 >= -eps && d2 >= -eps && d3 >= -eps;
}

bool bridge_visible(const Vec2& h, const Vec2& b, const std::vector<Vec2>& poly, size_t b_index,
                    const std::vector<std::vector<Vec2>>& holes, size_t current_hole,
                    const std::vector<uint8_t>& merged, float eps) {
    const size_t pn = poly.size();
    for (size_t i = 0; i < pn; ++i) {
        if (i == b_index || (i + 1) % pn == b_index) continue;  // 桥接目标点的邻边
        if (segments_intersect2(h, b, poly[i], poly[(i + 1) % pn], eps)) return false;
    }
    for (size_t hi = 0; hi < holes.size(); ++hi) {
        if (hi != current_hole && merged[hi]) continue;
        const auto& loop = holes[hi];
        const size_t n = loop.size();
        for (size_t i = 0; i < n; ++i) {
            const Vec2& a = loop[i];
            const Vec2& c = loop[(i + 1) % n];
            if (hi == current_hole) {
                // 当前洞与桥接起点相接的两条边：允许在起点处相交。
                if (same2(a, h, eps) || same2(c, h, eps)) continue;
            }
            if (segments_intersect2(h, b, a, c, eps)) return false;
        }
    }
    // 桥接中点必须在当前多边形内部，且在所有未并入洞之外。
    Vec2 mid{ (h.x + b.x) * 0.5F, (h.y + b.y) * 0.5F };
    if (!point_in_loop(mid, poly, eps)) return false;
    for (size_t hi = 0; hi < holes.size(); ++hi) {
        if (hi != current_hole && merged[hi]) continue;
        if (point_in_loop(mid, holes[hi], eps)) return false;
    }
    return true;
}

bool strictly_inside_tri(const Vec2& p, const Vec2& a, const Vec2& b, const Vec2& c, float eps) {
    return orient2(a, b, p) > eps && orient2(b, c, p) > eps && orient2(c, a, p) > eps;
}

}  // namespace

double polygon_area_signed(const std::vector<Vec2>& loop) {
    double a = 0.0;
    const size_t n = loop.size();
    for (size_t i = 0; i < n; ++i) {
        const Vec2& p = loop[i];
        const Vec2& q = loop[(i + 1) % n];
        a += (double)p.x * (double)q.y - (double)p.y * (double)q.x;
    }
    return a * 0.5;
}

double polygon_area(const std::vector<Vec2>& outer, const std::vector<std::vector<Vec2>>& holes) {
    double a = polygon_area_signed(outer);
    for (const auto& h : holes) a -= std::fabs(polygon_area_signed(h));
    return a;
}

std::vector<Vec2> clean_loop(const std::vector<Vec2>& loop) {
    std::vector<Vec2> out;
    if (loop.empty()) return out;
    float scale = 1.0F;
    for (const Vec2& p : loop) scale = std::max(scale, std::max(std::fabs(p.x), std::fabs(p.y)));
    const float eps = 1e-7F * scale;
    for (const Vec2& p : loop) {
        if (out.empty() || !same2(out.back(), p, eps)) out.push_back(p);
    }
    while (out.size() > 1 && same2(out.front(), out.back(), eps)) out.pop_back();
    bool changed = true;
    while (changed && out.size() >= 3) {
        changed = false;
        std::vector<Vec2> next;
        next.reserve(out.size());
        const size_t n = out.size();
        for (size_t i = 0; i < n; ++i) {
            const Vec2& a = out[(i + n - 1) % n];
            const Vec2& b = out[i];
            const Vec2& c = out[(i + 1) % n];
            const float cr = orient2(a, b, c);
            const bool between = (b.x - a.x) * (b.x - c.x) + (b.y - a.y) * (b.y - c.y) <= 0.0F;
            if (std::fabs(cr) <= eps * std::max(1.0F, scale * 0.01F) && between) {
                changed = true;
                continue;
            }
            next.push_back(b);
        }
        out.swap(next);
    }
    return out;
}

bool triangulate_polygon(const std::vector<Vec2>& outer_in, const std::vector<std::vector<Vec2>>& holes_in,
                         std::vector<Vec2>& out_points, std::vector<std::array<uint32_t, 3>>& out_tris,
                         std::string* err) {
    auto fail = [&](const std::string& m) {
        if (err) *err = m;
        return false;
    };
    out_points.clear();
    out_tris.clear();

    std::vector<Vec2> outer = clean_loop(outer_in);
    if (outer.size() < 3) return fail("多边形外轮廓少于 3 个有效顶点");
    if (polygon_area_signed(outer) < 0.0) std::reverse(outer.begin(), outer.end());

    std::vector<std::vector<Vec2>> holes;
    for (const auto& raw : holes_in) {
        std::vector<Vec2> h = clean_loop(raw);
        if (h.size() < 3) continue;  // 退化洞忽略
        if (polygon_area_signed(h) > 0.0) std::reverse(h.begin(), h.end());
        holes.push_back(std::move(h));
    }

    float scale = 1.0F;
    for (const Vec2& p : outer) scale = std::max(scale, std::max(std::fabs(p.x), std::fabs(p.y)));
    for (const auto& h : holes) {
        for (const Vec2& p : h) scale = std::max(scale, std::max(std::fabs(p.x), std::fabs(p.y)));
    }
    const float eps = 1e-7F * scale;
    const double expected_area = polygon_area(outer, holes);
    if (!(expected_area > 1e-12 * (double)scale * scale)) return fail("多边形面积退化");

    // 洞必须在外轮廓内（取任一顶点做粗检；更深的自交由后续桥接/耳切失败兜底）。
    for (const auto& h : holes) {
        if (!point_in_loop(h[0], outer, eps)) return fail("孔洞不在外轮廓内");
    }

    // 洞按最右点 x 降序处理，桥接路径更短、更稳。
    std::vector<size_t> order(holes.size());
    std::iota(order.begin(), order.end(), 0);
    auto hole_max_x = [&](size_t idx) {
        float mx = -std::numeric_limits<float>::max();
        for (const Vec2& p : holes[idx]) mx = std::max(mx, p.x);
        return mx;
    };
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return hole_max_x(a) > hole_max_x(b); });

    std::vector<uint8_t> merged(holes.size(), 0);
    std::vector<Vec2> poly = outer;
    for (size_t hi : order) {
        const auto& hole = holes[hi];
        size_t start = 0;
        for (size_t i = 1; i < hole.size(); ++i) {
            if (hole[i].x > hole[start].x || (hole[i].x == hole[start].x && hole[i].y > hole[start].y)) start = i;
        }
        const Vec2 h = hole[start];
        size_t best = std::numeric_limits<size_t>::max();
        float best_d = std::numeric_limits<float>::max();
        for (size_t bi = 0; bi < poly.size(); ++bi) {
            if (same2(poly[bi], h, eps)) continue;
            if (!bridge_visible(h, poly[bi], poly, bi, holes, hi, merged, eps)) continue;
            const float dx = poly[bi].x - h.x, dy = poly[bi].y - h.y;
            const float d = dx * dx + dy * dy;
            if (d < best_d - 1e-12F) {
                best_d = d;
                best = bi;
            }
        }
        if (best == std::numeric_limits<size_t>::max()) return fail("无法为孔洞找到可见桥接边（洞/轮廓可能自交）");
        merged[hi] = 1;
        std::vector<Vec2> next;
        next.reserve(poly.size() + hole.size() + 2);
        for (size_t i = 0; i <= best; ++i) next.push_back(poly[i]);
        for (size_t k = 0; k < hole.size(); ++k) next.push_back(hole[(start + k) % hole.size()]);
        next.push_back(h);
        next.push_back(poly[best]);
        for (size_t i = best + 1; i < poly.size(); ++i) next.push_back(poly[i]);
        poly.swap(next);
    }

    const size_t n = poly.size();
    if (n < 3) return fail("合并孔洞后多边形退化");
    std::vector<uint32_t> idx(n);
    std::iota(idx.begin(), idx.end(), 0);
    const float area_eps = std::max(1e-10F, 1e-9F * scale * scale);

    auto emit = [&](uint32_t a, uint32_t b, uint32_t c) {
        const float cr = orient2(poly[a], poly[b], poly[c]);
        if (std::fabs(cr) <= area_eps) return;
        if (cr < 0.0F) std::swap(b, c);
        out_tris.push_back({ a, b, c });
    };

    while (idx.size() > 3) {
        bool found = false;
        const size_t m = idx.size();
        for (size_t i = 0; i < m; ++i) {
            const uint32_t ip = idx[(i + m - 1) % m];
            const uint32_t ic = idx[i];
            const uint32_t in = idx[(i + 1) % m];
            const Vec2& a = poly[ip];
            const Vec2& b = poly[ic];
            const Vec2& c = poly[in];
            const float cr = orient2(a, b, c);
            if (cr <= area_eps) continue;  // 凹点/共线点不能做耳
            bool blocked = false;
            for (size_t j = 0; j < m; ++j) {
                const uint32_t ij = idx[j];
                if (ij == ip || ij == ic || ij == in) continue;
                const Vec2& p = poly[ij];
                if (same2(p, a, eps) || same2(p, b, eps) || same2(p, c, eps)) continue;
                if (strictly_inside_tri(p, a, b, c, eps)) {
                    blocked = true;
                    break;
                }
                // 桥接产生的点在三角形边上：若在非端点边上，也视为阻挡（避免重叠耳）。
                if (point_in_triangle(p, a, b, c, eps)) {
                    blocked = true;
                    break;
                }
            }
            if (blocked) continue;
            emit(ip, ic, in);
            idx.erase(idx.begin() + (long)i);
            found = true;
            break;
        }
        if (!found) {
            // 退化兜底：先移除完全共线的中间点（可能由桥接/偏移产生）。
            bool removed = false;
            for (size_t i = 0; i < m; ++i) {
                const uint32_t ip = idx[(i + m - 1) % m];
                const uint32_t ic = idx[i];
                const uint32_t in = idx[(i + 1) % m];
                if (std::fabs(orient2(poly[ip], poly[ic], poly[in])) <= area_eps) {
                    idx.erase(idx.begin() + (long)i);
                    removed = true;
                    break;
                }
            }
            if (removed) continue;
            // 最后兜底：允许仅按严格内部点判断，选面积最大的凸耳。
            size_t best_i = std::numeric_limits<size_t>::max();
            float best_area = 0.0F;
            for (size_t i = 0; i < m; ++i) {
                const uint32_t ip = idx[(i + m - 1) % m];
                const uint32_t ic = idx[i];
                const uint32_t in = idx[(i + 1) % m];
                const float cr = orient2(poly[ip], poly[ic], poly[in]);
                if (cr <= area_eps || cr <= best_area) continue;
                bool blocked = false;
                for (size_t j = 0; j < m; ++j) {
                    const uint32_t ij = idx[j];
                    if (ij == ip || ij == ic || ij == in) continue;
                    const Vec2& p = poly[ij];
                    if (same2(p, poly[ip], eps) || same2(p, poly[ic], eps) || same2(p, poly[in], eps)) continue;
                    if (strictly_inside_tri(p, poly[ip], poly[ic], poly[in], eps)) { blocked = true; break; }
                }
                if (blocked) continue;
                best_area = cr;
                best_i = i;
            }
            if (best_i == std::numeric_limits<size_t>::max()) return fail("多边形三角化失败（自交或退化）");
            emit(idx[(best_i + m - 1) % m], idx[best_i], idx[(best_i + 1) % m]);
            idx.erase(idx.begin() + (long)best_i);
        }
    }
    if (idx.size() == 3) emit(idx[0], idx[1], idx[2]);
    if (out_tris.empty() && expected_area > 1e-9) return fail("多边形三角化没有得到三角形");

    double tri_area = 0.0;
    for (const auto& t : out_tris) {
        tri_area += 0.5 * std::fabs((double)orient2(poly[t[0]], poly[t[1]], poly[t[2]]));
    }
    if (std::fabs(tri_area - expected_area) > 0.02 * std::max(1.0, std::fabs(expected_area))) {
        return fail("多边形三角化面积不守恒（轮廓可能自交）");
    }
    out_points = std::move(poly);
    return true;
}

}  // namespace maque::rt::mdl
