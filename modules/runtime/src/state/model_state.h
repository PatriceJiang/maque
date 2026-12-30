/* MQM v1 运行时模型状态：模型句柄表（编译产物 + 已上传网格）与模型实例映射。
 * 句柄是**场景作用域**：clear_asset_caches 清空本文件全部状态；next_model_handle 单调不回退
 * （场景重载后旧句柄不会别名到新模型）。详见 docs/40。 */
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "../model/model_types.h"

namespace maque::rt {

/* 一个已注册的模型句柄：编译产物 + 每个网格桶的 GPU 上传句柄（runtime:// 编号，-1 = 未上传）。 */
struct ModelRuntime {
    mdl::ModelAsset asset;
    bool uploaded = false;
    std::vector<int32_t> mesh_handles;
};

/* 一次模型实例化的节点映射：root 与 asset 分组/网格桶一一对应。
 * 根/分组/叶实体均登记到 Engine::model_entity_root（任意节点 → 根）；根实体 id 是实例键。 */
struct ModelInstanceRuntime {
    int32_t model = 0;
    int32_t root = -1;
    std::vector<int32_t> part_entities;                        /* 与 asset.parts 同序的叶节点 id */
    std::unordered_map<std::string, int32_t> group_entities;   /* 分组路径 → 分组节点 id */
};

}  // namespace maque::rt
