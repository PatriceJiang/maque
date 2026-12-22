#include "core/observability/mq_obs.h"

#include <cmath>
#include <deque>
#include <map>
#include <string>
#include <cstdio>
#include <print>

struct mq_obs_ctx {
    std::deque<std::string> events;                       // 环形（保留尾部）
    size_t                 event_cap = 256;
    std::map<std::string, double> counters;               // 有序：确定性 JSON 输出
    std::map<std::string, double> gauges;
    std::string            dump;
};

static void json_escape(std::string& out, const char* s) {
    for (const char* p = s; p && *p; ++p) {
        const unsigned char c = (unsigned char)*p;
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", (unsigned)c);
                    out += buf;
                } else out += (char)c;
                break;
        }
    }
}

extern "C" {

mq_obs_ctx* mq_obs_create(void) { return new mq_obs_ctx(); }
void mq_obs_destroy(mq_obs_ctx* ctx) { delete ctx; }

void mq_obs_event(mq_obs_ctx* ctx, const char* domain, int level, const char* event) {
    if (!ctx) return;
    std::string line;
    line.reserve(128);
    line += "{\"domain\":\""; json_escape(line, domain ? domain : "");
    line += "\",\"level\":"; line += std::to_string(level);
    line += ",\"event\":\""; json_escape(line, event ? event : "");
    line += "\"}";
    ctx->events.push_back(std::move(line));
    while (ctx->events.size() > ctx->event_cap) ctx->events.pop_front();
    /* 输出到 stderr 而非 stdout：避免在 MAQUE_CONTROL=- 模式下污染 stdout 的 JSON-RPC 响应流。 */
    std::print(stderr, "{}\n", ctx->events.back());       // JSON Lines
    std::fflush(stderr);
}

void mq_obs_counter_add(mq_obs_ctx* ctx, const char* name, double delta) {
    if (ctx && name) ctx->counters[name] += delta;
}
void mq_obs_gauge_set(mq_obs_ctx* ctx, const char* name, double value) {
    if (ctx && name) ctx->gauges[name] = value;
}
double mq_obs_gauge_get(mq_obs_ctx* ctx, const char* name) {
    if (!ctx || !name) return 0.0;
    auto it = ctx->gauges.find(name);
    return it == ctx->gauges.end() ? 0.0 : it->second;
}

const char* mq_obs_dump_json(mq_obs_ctx* ctx) {
    if (!ctx) return "{}";
    ctx->dump.clear();
    ctx->dump += "{\"metrics\":{";
    auto emit_num = [&](double v) {
        if (!std::isfinite(v)) ctx->dump += "0";
        else ctx->dump += std::to_string(v);
    };
    bool first = true;
    for (auto& [k, v] : ctx->counters) {
        if (!first) ctx->dump += ',';
        first = false;
        ctx->dump += '"'; json_escape(ctx->dump, k.c_str()); ctx->dump += "\":";
        emit_num(v);
    }
    for (auto& [k, v] : ctx->gauges) {
        if (ctx->counters.count(k)) continue;             // 同名避免产出重复 JSON key
        if (!first) ctx->dump += ',';
        first = false;
        ctx->dump += '"'; json_escape(ctx->dump, k.c_str()); ctx->dump += "\":";
        emit_num(v);
    }
    ctx->dump += "},\"events\":[";
    for (size_t i = 0; i < ctx->events.size(); ++i) {
        if (i) ctx->dump += ',';
        ctx->dump += ctx->events[i];
    }
    ctx->dump += "]}";
    return ctx->dump.c_str();
}

} // extern "C"
