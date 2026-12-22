/* 脚本与实例子系统状态：docs/34 包清单、节点事件处理器、全局消息监听与动态实例操作队列。 */
#pragma once

#include "../runtime_scene.h"

namespace maque::rt {

/* docs/34 P0：每语言一个 JS VM + 包/模块/实例 */
struct ModulePackage {
    bool active = false;
    std::string id, version, key;    // key = id@version
    std::string root_dir;            // 包根（本地绝对路径）
    std::string scene_rel;           // 场景目录相对包根（"" / "towers/arrow"）
};

/* 节点事件处理器记录（注册序即派发序，确定性）。 */
struct NodeHandler {
    std::string event;
    std::string handler;
    int instance = 0;                // 场景实例（旧路径/诊断）
    int slot = -1;
    mq_script_instance* script_inst = nullptr;   // docs/34：注册它的脚本实例（新路径）
};

/* 全局消息总线监听记录（msg_subscribe / msg_publish；docs/14 §全局消息）。 */
struct MsgListener {
    int id = 0;
    std::string bus, subject, event, handler;
    int instance = 0;                // -3=global, -2=overlay, >=0=scene instance
    int slot = -1;                   // 旧路径脚本槽位（热重载时按槽位清订阅）
    bool module = false;             // docs/34 模块路径（handler 是 VM 全局函数）
    mq_script_instance* module_inst = nullptr;
    mq_script_vm* module_vm = nullptr;
};

/* 动态场景实例操作（帧边界 FIFO 生效；docs/32）。 */
struct InstanceOp {
    int kind = 0;                    // 0=instantiate 1=unload 2=reload
    int instance = -1;
    int parent = -1;                 // 挂载壳实体（-1 = 世界根）
    std::string source;              // VFS 路径
};

}  // namespace maque::rt
