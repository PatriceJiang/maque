/* MQM 布尔运算：add / cut / intersect（三角形 BSP CSG）。
 * 目标：游戏道具可用的“视觉 CSG”，不是 Sculta 级水密 B-rep 认证内核。
 * 要求：输入为闭合实体（每个无向边恰好被两个三角形共享）；输出三角网格，材质仍由部件统一指定，
 * BSP 会拆分三角形并插值 UV；法线由 mesh_finalize 依据最终绕序重新计算。
 * 已知边界：共面/贴合/极薄/自交输入可能产生退化/数值瑕疵；大规模网格（>数万三角形）可能较慢。
 * 失败返回 false 并写 err。 */
#pragma once

#include "model_mesh.h"

#include <string>

namespace maque::rt::mdl {

bool mesh_csg_union(const MeshData& a, const MeshData& b, MeshData& out, std::string& err);
bool mesh_csg_subtract(const MeshData& a, const MeshData& b, MeshData& out, std::string& err);
bool mesh_csg_intersect(const MeshData& a, const MeshData& b, MeshData& out, std::string& err);

}  // namespace maque::rt::mdl
