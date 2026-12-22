/* 键值存储装配（docs/25）：spec/uid/session 解析，切场景按新目录重建
 *
 * 从 runtime.cpp 拆出（plans/25 第 1 阶段，纯搬运）：实现与顺序不变。 */
#include "../runtime_engine.h"

namespace maque::rt {

/* ---- 键值存储（docs/25）----
 * 模式与根：MAQUE_STORAGE（spec）> 默认 file://<场景目录>/.maque（远程场景/只读目录由模块退到 XDG 数据目录）；
 * 命名空间：MAQUE_UID / MAQUE_SESSION（缺省 "default" / "main"）→ 键空间 <uid>/<session>/<key>。
 * 切场景时按新场景目录重建（旧实例销毁）。 */
static std::string remote_origin_id(const std::string& url) {
    const size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos) return "remote";
    const size_t host_start = scheme_end + 3;
    const size_t path_start = url.find('/', host_start);
    const std::string origin = url.substr(0, path_start == std::string::npos ? url.size() : path_start);
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : origin) { h ^= c; h *= 1099511628211ull; }
    char buf[32];
    std::snprintf(buf, sizeof buf, "origin_%016llx", (unsigned long long)h);
    return buf;
}

void Engine::storage_setup() {
    if (storage) { mq_storage_destroy(storage); storage = nullptr; }
    const char* spec_env = cfg.storage.empty() ? nullptr : cfg.storage.c_str();
    const char* uid = cfg.uid.empty() ? nullptr : cfg.uid.c_str();
    const char* session = cfg.session.empty() ? nullptr : cfg.session.c_str();

    const bool remote = scn_full_path.rfind("http://", 0) == 0 || scn_full_path.rfind("https://", 0) == 0;
    std::string spec;
    if (spec_env && *spec_env) spec = spec_env;
#ifdef MQ_PLATFORM_WASM
    else spec = "mem://";
#else
    else if (!remote) {
        /* 默认：**场景目录**旁的 .maque（跑 `scenes/sokoban/sokoban.scn` → scenes/sokoban/.maque；
         * 场景就在 CWD 时 → <CWD>/.maque）。远程场景没有可写目录 → 交给模块的 XDG 兜底。 */
        std::error_code ec;
        const auto abs = std::filesystem::absolute(std::filesystem::path(scn_dir.empty() ? "." : scn_dir) / ".maque", ec);
        spec = "file://" + (ec ? (std::filesystem::path(scn_dir.empty() ? "." : scn_dir) / ".maque").string() : abs.string());
    } else {
        /* 远程场景按 origin 隔离本地存档命名空间，防止跨源游戏读写彼此存档。 */
        std::string origin_base;
        if (!cfg.storage_root.empty()) origin_base = cfg.storage_root;
#ifdef _WIN32
        if (origin_base.empty()) {
            const char* ad = std::getenv("APPDATA");
            origin_base = (ad && *ad) ? std::string(ad) + "\\maque\\storage" : ".\\maque_storage";
        }
#else
        if (origin_base.empty()) {
            const char* xdg = std::getenv("XDG_DATA_HOME");
            const char* home = std::getenv("HOME");
            origin_base = (xdg && *xdg) ? std::string(xdg) + "/maque/storage"
                        : (home && *home) ? std::string(home) + "/.local/share/maque/storage"
                                          : "./maque_storage";
        }
#endif
        const std::filesystem::path isolated = std::filesystem::path(origin_base) / "origins" / remote_origin_id(scn_full_path);
        spec = "file://" + isolated.string();
    }
#endif

    storage = mq_storage_create(spec.c_str(), uid, session);
    if (!storage) {
        std::print(stderr, "runtime: storage 创建失败（spec='{}'）→ 回退 mem://（不落盘）\n", spec);
        storage = mq_storage_create("mem://", uid, session);
    }
    if (storage) {
        std::print("runtime: storage mode='{}' root='{}' ns='{}'\n",
                   mq_storage_mode(storage), mq_storage_root(storage), mq_storage_ns(storage));
    }
}

}  // namespace maque::rt
