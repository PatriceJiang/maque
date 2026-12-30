/* MQM 几何算法公共的 2D 类型与多边形三角化（ear clipping + 洞桥接）。
 * 纯 CPU、无 Engine 依赖；供 extrude2d / loft / sweep / gear / bevel / shell 共用。
 *
 * 约定：outer 逆时针（CCW）；holes 顺时针（CW）。函数内部会规范化方向，
 * 输出 out_points（规范化后的点表，可能含桥接重复点）与 CCW 三角索引。 */
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace maque::rt::mdl {

struct Vec2 {
    float x = 0.0F;
    float y = 0.0F;
};

struct Vec3 {
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3 operator*(const Vec3& a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline Vec3 operator/(const Vec3& a, float s) { return { a.x / s, a.y / s, a.z / s }; }
inline float dot3(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross3(const Vec3& a, const Vec3& b) {
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
inline float length3(const Vec3& a) { return std::sqrt(dot3(a, a)); }
inline Vec3 normalize3(const Vec3& a) {
    const float l = length3(a);
    return l > 1e-12F ? a / l : Vec3{ 0.0F, 0.0F, 0.0F };
}

inline float cross2(const Vec2& a, const Vec2& b) { return a.x * b.y - a.y * b.x; }
inline Vec2 operator+(const Vec2& a, const Vec2& b) { return { a.x + b.x, a.y + b.y }; }
inline Vec2 operator-(const Vec2& a, const Vec2& b) { return { a.x - b.x, a.y - b.y }; }
inline Vec2 operator*(const Vec2& a, float s) { return { a.x * s, a.y * s }; }
inline float dot2(const Vec2& a, const Vec2& b) { return a.x * b.x + a.y * b.y; }
inline float length2(const Vec2& a) { return std::sqrt(dot2(a, a)); }

/* 有符号面积：CCW 为正。 */
double polygon_area_signed(const std::vector<Vec2>& loop);
double polygon_area(const std::vector<Vec2>& outer, const std::vector<std::vector<Vec2>>& holes);

/* 三角化带洞简单多边形。
 * 成功：out_points = 规范化后的外环 + 各洞（含桥接重复点）；out_tris 为 CCW 三角索引（指向 out_points）。
 * 失败：返回 false 并在 err 写原因（自交、洞不可见、退化等）。
 * 注意：输出点表不保证无重复；调用方可按 (x,y) 再焊接/去重。 */
bool triangulate_polygon(const std::vector<Vec2>& outer, const std::vector<std::vector<Vec2>>& holes,
                         std::vector<Vec2>& out_points, std::vector<std::array<uint32_t, 3>>& out_tris,
                         std::string* err = nullptr);

/* 简单闭合环清理：去连续重复点与共线点；不改变绕序。返回清理后的环。 */
std::vector<Vec2> clean_loop(const std::vector<Vec2>& loop);

}  // namespace maque::rt::mdl
