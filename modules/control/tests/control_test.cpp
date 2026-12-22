// 控制平面单测：JSON-RPC 帧 + 方法分发
#include "core/control/mq_control.h"
#include <print>
#include <cstring>
static int g_failures = 0;
#define CHECK(c) do { if(!(c)){ std::print("FAIL {}:{}\n", __FILE__, __LINE__); ++g_failures; } } while(0)
static int h_perf(void*, const char*, const mq_json*, char* out, size_t cap) {
    std::snprintf(out, cap, "{\"frames\":42}"); return 0;
}
/* 独立单测不链接 maque_gencontrol，提供最小变更判定桩验证只读门控逻辑。 */
extern "C" int mq_control_is_mutating(const char* method) {
    return method && std::strcmp(method, "Scene.save") == 0 ? 1 : 0;
}
int main() {
    mq_control* c = mq_control_create();
    mq_control_register(c, "Perf.get", h_perf, nullptr);
    const char* r1 = mq_control_dispatch(c, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"Perf.get\"}");
    CHECK(std::strstr(r1, "\"id\":1") && std::strstr(r1, "\"frames\":42") && std::strstr(r1, "\"result\""));
    const char* r2 = mq_control_dispatch(c, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"Nope\"}");
    CHECK(std::strstr(r2, "-32601") && std::strstr(r2, "method not found"));
    // ---- 自省：方法枚举（MCP tools/list 的来源）----
    mq_control_register(c, "Scene.info", h_perf, nullptr);
    CHECK(mq_control_method_count(c) == 2);
    CHECK(std::strcmp(mq_control_method_at(c, 0), "Perf.get") == 0);      // 字典序
    CHECK(std::strcmp(mq_control_method_at(c, 1), "Scene.info") == 0);
    CHECK(mq_control_method_at(c, 5) == nullptr);

    // ---- MCP 包装（docs/11 §2）----
    const char* m1 = mq_control_dispatch_mcp(c, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\"}");
    CHECK(std::strstr(m1, "protocolVersion") && std::strstr(m1, "maque"));

    const char* m2 = mq_control_dispatch_mcp(c, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}");
    CHECK(std::strstr(m2, "\"Perf.get\"") && std::strstr(m2, "\"Scene.info\"") && std::strstr(m2, "inputSchema"));

    const char* m3 = mq_control_dispatch_mcp(c,
        "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"Perf.get\",\"arguments\":{}}}");
    CHECK(std::strstr(m3, "content") && std::strstr(m3, "frames"));

    const char* m4 = mq_control_dispatch_mcp(c,
        "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"Nope\",\"arguments\":{}}}");
    CHECK(std::strstr(m4, "isError"));

    const char* m5 = mq_control_dispatch_mcp(c, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");
    CHECK(std::strstr(m5, "{}"));

    const char* m6 = mq_control_dispatch_mcp(c, "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"nope/nope\"}");
    CHECK(std::strstr(m6, "-32601"));

    // ---- 只读会话防绕过（DOM 解析后拦截；防 params 内 method 伪造与 MCP tools/call 绕过）----
    {
        int saved = 0;
        mq_control_register(c, "Scene.save", [](void* u, const char*, const mq_json*, char* out, size_t cap) {
            ++(*(int*)u);
            std::snprintf(out, cap, "{\"ok\":true}");
            return 0;
        }, &saved);
        mq_control_set_read_only(c, 1);
        const char* bypass1 = mq_control_dispatch(c,
            "{\"jsonrpc\":\"2.0\",\"id\":10,\"params\":{\"method\":\"Scene.info\"},\"method\":\"Scene.save\"}");
        CHECK(std::strstr(bypass1, "-32001") && saved == 0);
        const char* bypass2 = mq_control_dispatch(c,
            "{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"\\u0053cene.save\"}");
        CHECK(std::strstr(bypass2, "-32001") && saved == 0);
        const char* bypass3 = mq_control_dispatch_mcp(c,
            "{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"tools/call\",\"params\":{\"name\":\"Scene.save\",\"arguments\":{}}}");
        CHECK(std::strstr(bypass3, "-32001") && saved == 0);
        CHECK(mq_control_rejected(c) == 3u);
        mq_control_set_read_only(c, 0);
    }

    mq_control_destroy(c);
    if (g_failures == 0) { std::print("control_test: all checks passed\n"); return 0; }
    return 1;
}
