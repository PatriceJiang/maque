/* MQM 几何算子：镜像/对齐/extrude2d/revolve/gear/loft/sweep。
 * 纯 CPU；输入输出均为 MeshData（pos+uv，Y-up，DSL 单位），法线由后续 mesh_finalize 统一计算。
 * 所有返回的实体应闭合且 CCW 朝外（可用有符号体积检查）；失败返回 false 并写 err（中文，面向脚本作者）。 */
#pragma once

#include "model_mesh.h"
#include "model_poly.h"

#include <string>
#include <vector>

namespace maque::rt::mdl {

/* axis: 0=X 1=Y 2=Z；mode: 0=min 1=center 2=max。 */
bool mesh_mirror(const MeshData& in, int axis, MeshData& out, std::string& err);
bool mesh_align(const MeshData& in, int axis, int mode, float value, MeshData& out, std::string& err);
/* align_z0/align_y0：把模型最低 Y 平移到 value（Y-up 下对齐底面）。 */
bool mesh_align_min_y(const MeshData& in, float value, MeshData& out, std::string& err);
/* on(base, gap)：把 in 的最低 Y 放到 base 的最高 Y + gap；不改变 X/Z（Sculta on 的 Y-up 对应）。 */
bool mesh_on(const MeshData& in, const MeshData& base, float gap, MeshData& out, std::string& err);

enum class Plane2D { XY, XZ, YZ };
/* 2D 轮廓沿所选平面的法线挤出：
 *   XY -> 轮廓 (x,y)，沿 Z 从 d0 到 d1；
 *   XZ -> 轮廓 (x,z)，沿 Y 从 d0 到 d1（默认面向 Y-up 地板/立面）；
 *   YZ -> 轮廓 (y,z)，沿 X 从 d0 到 d1。
 * holes：每个洞是 2D 闭轮廓（方向任意，内部规范化）；洞必须在外轮廓内。
 * 输出闭合实体：两端盖 + 侧壁；端盖用 triangulate_polygon；UV 端盖=平面坐标、侧壁=周长/深度。 */
bool mesh_extrude2d(const std::vector<Vec2>& profile, const std::vector<std::vector<Vec2>>& holes,
                    float d0, float d1, Plane2D plane, MeshData& out, std::string& err);

/* 旋转体：绕 Y 轴旋转 (r, y) 轮廓（r>=0，单位 DSL 单位）。
 * - 轮廓首尾相同（闭轮廓）：按闭合环旋转（可做空心环/碗）；不封轴。
 * - 轮廓不闭合：两端自动补到 r=0 的轴点并封口（实心旋转体）。
 * - segs 3..128；输出闭合实体，UV u=角度*r_max，v=轮廓弧长。 */
bool mesh_revolve(const std::vector<Vec2>& profile, int segs, MeshData& out, std::string& err);

/* 渐开线直齿圆柱齿轮：轴线 +Y，齿 0 在 +X 方向；居中于原点（由调用方 at/y0 平移）。
 * teeth>=3, module>0, height>0, pressure_angle 5..35 度, bore>=0 且小于齿根圆半径。
 * 齿廓用渐开线近似（每侧多个采样点）+ 齿顶/齿根圆弧；bore>0 时端盖带圆孔；闭合实体。 */
bool mesh_gear(int teeth, float module, float height, float pressure_angle_deg, float bore,
               MeshData& out, std::string& err);

/* 放样：sections 为 [(y, [(x,z),...]), ...]（Y-up；截面在 XZ 平面）。
 * - 所有截面顶点数相同：按原顶点顺序直接连接（不做重采样；exact=true 时顶点数不同直接报错）。
 * - 顶点数不同且 !exact：按周长等弧长重采样到 segs 个点（segs 8..128，缺省 24）。
 * - 至少 2 个截面；输出闭合实体（上下盖用 triangulate_polygon；侧壁四边形）。 */
struct LoftSection {
    float y = 0.0F;
    std::vector<Vec2> profile;  // (x, z)
};
bool mesh_loft(const std::vector<LoftSection>& sections, int segs, bool exact, MeshData& out, std::string& err);

/* 扫掠：profile2d 是局部截面 (u,v)，path 是 3D 折线；用平行输运标架沿路径扫掠。
 * - 起始标架：T=首段切线；若 |T·Y|<0.99 取 U=normalize(Y×T), V=T×U；否则 U=X, V=T×U。
 * - 路径每个采样点一个截面；scale 从 1 线性变到 scale_end；twist 为总扭转角（度，绕切线）。
 * - 非闭合路径两端用三角化封盖；closed=true 时首尾相连、不封盖（要求首尾不重合；不强制标架闭合）。
 * - 路径至少 2 点、相邻不重合；输出闭合（或闭合环）实体；UV u=轮廓周长参数，v=路径弧长。 */
bool mesh_sweep(const std::vector<Vec2>& profile, const std::vector<Vec3>& path, float scale_end,
                float twist_deg, bool closed, MeshData& out, std::string& err);

}  // namespace maque::rt::mdl
