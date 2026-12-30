/* MQM 拓扑修饰：bevel / shell / extrude(faces)。
 * 纯 CPU；把三角形汤按“共面相邻”重建为多边形面（可带孔洞环），再生成新几何。
 *
 * 适用范围（v1）：
 *  - 输入应是闭合的、分片平面的多面体（基础图元、extrude2d/revolve/gear/loft/sweep、CSG 结果均可）；
 *    球面/曲面由许多小平面片组成，bevel(all) 会按每个小片处理（可行但面数大）。
 *  - bevel 支持选择器：all / sharp / sharp:<deg> / vertical / horizontal / top_rim / bottom_rim / boundary；
 *    seam / between(...) / on(...) / outer_rim 等更复杂的语义选择器不支持（明确报错）。
 *    segs 目前只支持 1（等宽倒角）；>1 报错（不假装圆角）。
 *  - shell 支持闭合多面体；open_top=true 时去掉朝上的顶面并连接内外壁形成开口壳体。
 *  - extrude(faces,d) 支持 face 选择器 top/bottom/front/back/left/right/sides/all；
 *    “top” 等按面法线在主轴上分类；多个相邻面同时挤出时各自独立挤出，接缝可能重叠（不承诺布尔并）。
 *  - 新生成面使用平面投影 UV（UV 沿主轴/法线方向按米生成）；不保留原始 UV 布局。
 *
 * 失败（非闭合、面退化、带孔面的不支持操作、bevel 宽度过大导致内缩自交等）返回 false 并写中文 err。 */
#pragma once

#include "model_mesh.h"

#include <string>

namespace maque::rt::mdl {

/* edge_selector: "all" | "sharp" | "sharp:<deg>" | "vertical" | "horizontal" | "top_rim" | "bottom_rim" | "boundary" */
bool mesh_bevel(const MeshData& in, const std::string& edge_selector, float width, int segs,
                MeshData& out, std::string& err);

/* thickness>0；open_top=true 去掉朝上的顶面并生成内外壁之间的环形封边。 */
bool mesh_shell(const MeshData& in, float thickness, bool open_top, MeshData& out, std::string& err);

/* face_selector: "top"|"bottom"|"front"|"back"|"left"|"right"|"sides"|"all"；distance 必须 > 0（负值/内缩未实现）。 */
bool mesh_extrude_faces(const MeshData& in, const std::string& face_selector, float distance,
                        MeshData& out, std::string& err);

}  // namespace maque::rt::mdl
