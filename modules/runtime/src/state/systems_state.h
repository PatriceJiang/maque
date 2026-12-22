/* 玩法子系统状态：Tween 补间、帧定时器、2D/3D 粒子池、属性动画片段与导航代理路径。 */
#pragma once

#include "../runtime_scene.h"

namespace maque::rt {

struct SystemsRuntime {
    struct Tween { int entity; std::string path; float from, to, elapsed, duration; int easing; };
    std::vector<Tween> tweens;

    /* 定时器：帧驱动，确定性 */
    struct Scheduled { std::string handler; float interval, remaining; bool repeat; };
    std::vector<Scheduled> schedules;
    std::vector<int> pending_destroy;              // node_destroy：帧边界统一销毁

    /* 2D 粒子（docs/15 §4）：CPU、确定性、池化 */
    struct Particle {
        int owner = -1;
        float x = 0, y = 0, vx = 0, vy = 0, life = 0, max_life = 1;
        float size = 2;
        float r = 1, g = 1, b = 1;
    };
    std::vector<Particle> particles;
    std::vector<int> emitter_accum;                // 每个发射器的发射累加器（按实体 id 排序使用）

    /* plans/27 3D 粒子：CPU 确定性模拟；渲染在 extract_3d 里转成实例化 billboard 批。 */
    struct Particle3D {
        int owner = -1;
        float x = 0, y = 0, z = 0, vx = 0, vy = 0, vz = 0;
        float age = 0, life = 1;
        float gx = 0, gy = 0, gz = 0;              // 生成时的重力（发射器后改不影响已生成粒子）
        float size0 = 0.2F, size1 = 0.05F;
        float rot = 0.0F, rot_speed = 0.0F;
        float c0[4] = { 1, 1, 1, 1 }, c1[4] = { 1, 1, 1, 0 };
    };
    std::vector<Particle3D> particles3d;
    std::unordered_map<int, uint32_t> particle3d_accum;  // 实体 → 定点发射累加器（/1024）
    uint32_t max_particles = 2048;

    /* 2D 属性动画片段（docs/15 §2） */
    struct Clip {
        std::string name;
        float length = 0;
        bool loop = true;
        std::vector<std::string> paths;
        std::vector<uint8_t> blob;
    };
    std::vector<Clip> clips;
    int find_clip(const std::string& name) const {
        for (size_t i = 0; i < clips.size(); ++i) if (clips[i].name == name) return (int)i;
        return -1;
    }

    /* 导航代理路径缓存（按实体 id；path 为 [x,y] 交错世界坐标） */
    struct AgentPath {
        std::vector<float> path;
        uint32_t index = 0;
        float goal_x = 0.0F, goal_y = 0.0F;
        bool has_goal = false;
    };
    std::unordered_map<int, AgentPath> agent_paths;
};

}  // namespace maque::rt
