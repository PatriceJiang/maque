/* 动画子系统状态：Spine 2D（docs/27）与 DragonBones 2D（docs/36）运行时实例表。 */
#pragma once

#include "../runtime_scene.h"

namespace maque::rt {

struct Engine;

struct SpineRuntime {
    struct Instance {
        int entity = -1;                       // 实体 id
        Engine* eng = nullptr;                 // 回指（事件回调要把事件投给脚本总线）
        uint32_t comp = 0;                     // 组件 type_id（定位 blob）
        mq_spine_data* data = nullptr;         // 骨架数据（装配期建，切场景/退出时销毁）
        mq_spine_instance* inst = nullptr;
        std::string skel_path;                 // VFS 路径（诊断/截图报告用）
        std::string atlas_path;
        std::string tex_dir;                   // 页纹理目录（含结尾 '/'）
        std::vector<std::string> anim_names;   // 动画清单快照（声明序，稳定）
        std::vector<std::string> skin_names;
        struct Page { std::string name; int width = 0, height = 0; uint64_t handle = 0; int pma = 0; };
        std::vector<Page> pages;
        /* 每帧 CPU 绘制缓冲（复用，避免逐帧分配；容量按骨架规模一次到位）
         * darks = 两色着色（TintBlack）的逐顶点**暗色**通道（4 分量/顶点，长度同 cols）。 */
        std::vector<float> verts, uvs, cols, darks, tverts;
        std::vector<uint32_t> idxs;
        std::vector<mq_spine_batch> batches;
        SpineTexCtx tex_ctx;                   // 纹理回调 user（活到 data 销毁）
        mq_spine_draw draw{};
        int last_anim = -1;                    // 上一帧播放的动画下标（检测组件字段变化）
        int z = 0;                             // 本帧排序键（z_index*100000 + 实体 id）
        std::vector<mq_spine_skin*> own_skins;
        mq_spine_skin* composed = nullptr;     // 最近一次 spine_skin_compose 的结果（诊断用）
        int events_last = 0;
    };

    std::vector<Instance> items;   // 实例表（push_back 后定型：回调 user 指向元素）
};

/* DragonBones 2D（docs/36、组件 anim.DragonBonesSkeleton）：与 SpineRuntime 同构。
 * 实例是**派生数据**（不进快照/校验和）：唯一真相 = 组件字段 + 骨架/图集资源。 */
struct DragonBonesRuntime {
    struct Instance {
        int entity = -1;
        Engine* eng = nullptr;
        uint32_t comp = 0;
        mq_db_data* data = nullptr;
        mq_db_instance* inst = nullptr;
        std::string skel_path;
        std::string atlas_path;
        std::string tex_dir;                       // 图集页所在 VFS 目录（含结尾 '/'）
        std::string armature_name;
        std::vector<std::string> anim_names;       // 动画清单快照（声明序，稳定）
        std::vector<std::string> skin_names;
        struct Page { std::string name; int width = 0, height = 0; uint64_t handle = 0; };
        std::vector<Page> pages;
        std::vector<float> verts, uvs, cols, tverts;
        std::vector<uint32_t> idxs;
        std::vector<mq_db_batch> batches;
        DbTexCtx tex_ctx;                          // 纹理回调 user（活到 data 销毁）
        mq_db_draw draw{};
        int last_anim = -1;
        int z = 0;
    };

    std::vector<Instance> items;
};

}  // namespace maque::rt
