// input 单元测试（docs/19/10）：事件流顺序 / 捕获→目标→冒泡 / 指针捕获 / click 合成 /
// 键盘焦点 / 录制→回放一致（输入即数据）。
#include "core/input/mq_input.h"

#include <cstring>
#include <print>
#include <vector>
#include <string>

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::print("FAIL {}:{}  {}\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

namespace {

/* 假节点树：0 为根，1/2 为子，路径 1→0。 */
int fake_parent(void*, int e) { return e == 1 || e == 2 ? 0 : -1; }

/* 命中测试：总是命中 1（模拟 UI 顶层控件）。 */
int hit_one(void*, const mq_input_event*, mq_input_target* out) {
    out->entity = 1; out->handle = 1;
    return 1;
}

struct Log { std::vector<std::string> seq; };

int record_handler(void* user, const mq_input_event* ev, mq_input_target* t) {
    auto* l = (Log*)user;
    const char* names[] = { "down", "up", "move", "wheel", "enter", "leave",
                            "click", "dclick", "keydown", "keyup", "text" };
    const char* ph[] = { "cap", "tgt", "bub" };
    l->seq.push_back(std::string(names[ev->type]) + ":" + ph[ev->phase] + ":" + std::to_string(t->entity));
    if (ev->type == MQ_INPUT_CLICK) return 1;    // 消费点击
    return 0;
}

mq_input_event ev(uint32_t type, float x, float y, uint32_t key = 0) {
    mq_input_event e{};
    e.type = type; e.x = x; e.y = y; e.key = key; e.pointer_id = 0;
    e.pointer_type = MQ_PLATFORM_POINTER_MOUSE; e.button = 0;
    return e;
}

} // namespace

int main() {
    // ---------- 1) 顺序 + 路径分发 + 指针捕获 + 状态 ----------
    mq_input* in = mq_input_create();
    CHECK(in != nullptr);
    mq_input_set_hit_test(in, hit_one, nullptr);
    mq_input_set_parent_fn(in, fake_parent, nullptr);
    Log log;
    mq_input_add_handler(in, record_handler, &log);

    mq_input_begin_frame(in, nullptr, 0);
    mq_input_event mv = ev(MQ_INPUT_POINTER_MOVE, 10, 10);
    mq_input_inject(in, &mv);
    mq_input_event dn = ev(MQ_INPUT_POINTER_DOWN, 10, 10);
    mq_input_inject(in, &dn);
    CHECK(mq_input_dispatch(in) == 2);
    // 路径：根(0) 捕获 → 目标(1) 目标阶段 → 根(0) 冒泡
    CHECK(log.seq.size() == 6);
    CHECK(log.seq[0] == "move:cap:0");
    CHECK(log.seq[1] == "move:tgt:1");
    CHECK(log.seq[2] == "move:bub:0");
    CHECK(log.seq[3] == "down:cap:0");
    CHECK(log.seq[4] == "down:tgt:1");
    CHECK(log.seq[5] == "down:bub:0");
    CHECK(mq_input_pointer_down(in, 0) == 1);
    CHECK(mq_input_get_capture(in, 0) == 1);      // 按下即捕获（独立语句：求值顺序）
    mq_input_end_frame(in, 0);

    // 捕获期间 Move 始终发给捕获者，即使命中测试会返回别的目标
    log.seq.clear();
    mq_input_begin_frame(in, nullptr, 1);
    mq_input_event mv2 = ev(MQ_INPUT_POINTER_MOVE, 40, 40);
    mq_input_inject(in, &mv2);
    mq_input_dispatch(in);
    CHECK(log.seq.size() == 3 && log.seq[1] == "move:tgt:1");
    mq_input_end_frame(in, 1);

    // Up → 合成 click（同点）并释放捕获
    log.seq.clear();
    mq_input_begin_frame(in, nullptr, 2);
    mq_input_event up = ev(MQ_INPUT_POINTER_UP, 10, 10);
    mq_input_inject(in, &up);
    mq_input_dispatch(in);
    CHECK(mq_input_pointer_down(in, 0) == 0);
    CHECK(mq_input_get_capture(in, 0) == -1);
    bool saw_click = false;
    for (auto& s : log.seq) if (s == "click:tgt:1") saw_click = true;
    CHECK(saw_click);
    mq_input_end_frame(in, 2);

    // 远距离 Up 不合成 click
    log.seq.clear();
    mq_input_begin_frame(in, nullptr, 3);
    mq_input_event d2 = ev(MQ_INPUT_POINTER_DOWN, 0, 0);
    mq_input_inject(in, &d2);
    mq_input_dispatch(in);
    mq_input_end_frame(in, 3);
    log.seq.clear();
    mq_input_begin_frame(in, nullptr, 4);
    mq_input_event u2 = ev(MQ_INPUT_POINTER_UP, 100, 100);
    mq_input_inject(in, &u2);
    mq_input_dispatch(in);
    for (auto& s : log.seq) CHECK(s != "click:tgt:1");
    mq_input_end_frame(in, 4);

    // ---------- 2) 键盘：焦点节点接收，状态可查 ----------
    mq_input_set_focus(in, 2);
    log.seq.clear();
    mq_input_begin_frame(in, nullptr, 5);
    mq_input_event kd = ev(MQ_INPUT_KEY_DOWN, 0, 0, MQ_KEY_SPACE);
    mq_input_inject(in, &kd);
    mq_input_dispatch(in);
    CHECK(mq_input_key_down(in, MQ_KEY_SPACE) == 1);
    CHECK(log.seq.size() == 3 && log.seq[1] == "keydown:tgt:2");
    mq_input_end_frame(in, 5);

    mq_input_begin_frame(in, nullptr, 6);
    mq_input_event ku = ev(MQ_INPUT_KEY_UP, 0, 0, MQ_KEY_SPACE);
    mq_input_inject(in, &ku);
    mq_input_dispatch(in);
    CHECK(mq_input_key_down(in, MQ_KEY_SPACE) == 0);
    mq_input_end_frame(in, 6);

    // ---------- 2b) consume 语义 + CANCEL 释放捕获（docs/19 §5/§6）----------
    {
        mq_input* c = mq_input_create();
        mq_input_set_hit_test(c, hit_one, nullptr);
        mq_input_set_parent_fn(c, fake_parent, nullptr);
        static int consumed_calls = 0;
        mq_input_add_handler(c, [](void* u, const mq_input_event*, mq_input_target* t) {
            ++*(int*)u;
            t->consumed = 1;                 // 显式消费
            return 0;
        }, &consumed_calls);
        mq_input_begin_frame(c, nullptr, 0);
        mq_input_event mv = ev(MQ_INPUT_POINTER_MOVE, 10, 10);
        mq_input_inject(c, &mv);
        mq_input_dispatch(c);
        CHECK(consumed_calls > 0);
        CHECK(mq_input_last_consumed(c) == 1);            // consume() 语义不再空转
        mq_input_end_frame(c, 0);
        mq_input_destroy(c);
    }
    {
        mq_input* c = mq_input_create();
        mq_input_set_hit_test(c, hit_one, nullptr);
        mq_input_begin_frame(c, nullptr, 0);
        mq_input_event dn = ev(MQ_INPUT_POINTER_DOWN, 10, 10);
        mq_input_inject(c, &dn);
        mq_input_dispatch(c);
        CHECK(mq_input_get_capture(c, 0) == 1);
        mq_input_end_frame(c, 0);
        // CANCEL：必须释放捕获（不合成 click）
        mq_input_begin_frame(c, nullptr, 1);
        mq_platform_pointer_event cancel{};
        cancel.type = MQ_PLATFORM_POINTER_CANCEL; cancel.pointer_id = 0;
        // 平台级 CANCEL 经 mq_input_begin_frame 的 device 路径进入
        mq_platform_pointer_event ptrs[1] = { cancel };
        mq_input_frame fr{};
        fr.pointers = ptrs; fr.pointer_cap = 1; fr.pointer_count = 1;
        mq_input_begin_frame(c, &fr, 1);
        mq_input_dispatch(c);
        CHECK(mq_input_get_capture(c, 0) == -1);          // 捕获已释放
        CHECK(mq_input_pointer_down(c, 0) == 0);
        mq_input_end_frame(c, 1);
        mq_input_destroy(c);
    }

    mq_input_destroy(in);

    // ---------- 3) 录制 → 回放：同一输入产生同一事件序列（docs/10 §3） ----------
    auto run = [](bool replaying, const void* log, size_t n, std::string* out) {
        mq_input* i2 = mq_input_create();
        mq_input_set_hit_test(i2, hit_one, nullptr);
        mq_input_set_parent_fn(i2, fake_parent, nullptr);
        Log l;
        mq_input_add_handler(i2, record_handler, &l);
        if (replaying) CHECK(mq_input_replay_begin(i2, log, n) == 0);
        else mq_input_record_begin(i2);
        for (uint64_t f = 0; f < 4; ++f) {
            mq_input_begin_frame(i2, nullptr, f);
            if (!replaying) {
                if (f == 1) { mq_input_event d = ev(MQ_INPUT_POINTER_DOWN, 5, 5); mq_input_inject(i2, &d); }
                if (f == 2) { mq_input_event m = ev(MQ_INPUT_POINTER_MOVE, 7, 9); mq_input_inject(i2, &m); }
                if (f == 3) { mq_input_event u = ev(MQ_INPUT_POINTER_UP, 5, 5); mq_input_inject(i2, &u); }
            }
            mq_input_dispatch(i2);
            mq_input_end_frame(i2, f);
        }
        std::string s;
        for (auto& x : l.seq) s += x + "|";
        *out = s;
        size_t bytes = 0;
        const void* bytes_ptr = mq_input_log_bytes(i2, &bytes);
        std::vector<uint8_t> copy;
        if (bytes_ptr && bytes) copy.assign((const uint8_t*)bytes_ptr, (const uint8_t*)bytes_ptr + bytes);
        mq_input_destroy(i2);
        return copy;
    };

    std::string seq_a;
    std::vector<uint8_t> rec = run(false, nullptr, 0, &seq_a);
    CHECK(!rec.empty());
    std::string seq_b;
    run(true, rec.data(), rec.size(), &seq_b);
    CHECK(!seq_a.empty());
    CHECK(seq_a == seq_b);

    // JSON 日志往返
    mq_input* i3 = mq_input_create();
    mq_input_event d = ev(MQ_INPUT_POINTER_DOWN, 3, 4);
    mq_input_event te{}; te.type = MQ_INPUT_TEXT; std::snprintf(te.text, sizeof te.text, "hi\"!");
    mq_input_record_begin(i3);
    mq_input_begin_frame(i3, nullptr, 0);
    mq_input_inject(i3, &d);
    mq_input_inject(i3, &te);
    mq_input_dispatch(i3);
    // 纯 DOWN 事件也应更新指针位置
    float px = 0, py = 0;
    mq_input_pointer_pos(i3, 0, &px, &py);
    CHECK(px == 3.0F && py == 4.0F);
    mq_input_end_frame(i3, 0);
    const char* json = mq_input_log_json(i3);
    CHECK(json && json[0] == '{' && std::strstr(json, "\"text\":\"hi\\\"!\"") != nullptr);
    mq_input* i4 = mq_input_create();
    CHECK(mq_input_log_load_json(i4, json) == 0);
    CHECK(mq_input_replaying(i4) == 1);
    mq_input_destroy(i4);
    mq_input_destroy(i3);

    // ---------- 4) 鼠标锁定 + 帧内累计相对位移 + 回放等价 ----------
    {
        mq_input* ml = mq_input_create();
        CHECK(mq_input_pointer_locked(ml) == 0);
        float dx = 99.0F, dy = 99.0F;
        mq_input_pointer_delta(ml, 0, &dx, &dy);
        CHECK(dx == 0.0F && dy == 0.0F);

        // 锁定模式下同帧多次相对移动累计求和，且不按绝对坐标差分
        mq_input_record_begin(ml);
        mq_platform_pointer_event p1{};
        p1.type = MQ_PLATFORM_POINTER_MOVE; p1.pointer_type = MQ_PLATFORM_POINTER_MOUSE;
        p1.x = 100; p1.y = 100; p1.dx = 10.0F; p1.dy = -4.0F;
        mq_platform_pointer_event p2{};
        p2.type = MQ_PLATFORM_POINTER_MOVE; p2.pointer_type = MQ_PLATFORM_POINTER_MOUSE;
        p2.x = 100; p2.y = 100; p2.dx = 5.0F; p2.dy = 6.0F;
        mq_platform_pointer_event p3{};
        p3.type = MQ_PLATFORM_POINTER_MOVE; p3.pointer_type = MQ_PLATFORM_POINTER_MOUSE;
        p3.x = 220; p3.y = 180; p3.dx = 0.0F; p3.dy = 0.0F;   // 锁定时绝不把 220-100 当成 dx
        mq_platform_pointer_event arr[3] = { p1, p2, p3 };
        mq_input_frame fr{};
        fr.pointers = arr; fr.pointer_cap = 3; fr.pointer_count = 3;
        fr.pointer_locked = 1;

        mq_input_begin_frame(ml, &fr, 0);
        CHECK(mq_input_pointer_locked(ml) == 1);
        mq_input_dispatch(ml);
        mq_input_pointer_delta(ml, 0, &dx, &dy);
        CHECK(dx == 15.0F && dy == 2.0F);
        mq_input_end_frame(ml, 0);

        // 下一帧无移动 → delta 清零
        mq_input_frame empty{};
        empty.pointer_locked = 1;
        mq_input_begin_frame(ml, &empty, 1);
        mq_input_dispatch(ml);
        mq_input_pointer_delta(ml, 0, &dx, &dy);
        CHECK(dx == 0.0F && dy == 0.0F);
        mq_input_end_frame(ml, 1);
        mq_input_record_end(ml);

        // JSON 录制 → 回放：锁定下的相对位移逐帧一致
        const char* rec_json = mq_input_log_json(ml);
        mq_input* rp = mq_input_create();
        CHECK(mq_input_log_load_json(rp, rec_json) == 0);
        mq_input_set_pointer_lock(rp, 1);
        mq_input_begin_frame(rp, nullptr, 0);
        CHECK(mq_input_pointer_locked(rp) == 1);              // 回放期间保持逻辑锁定态
        mq_input_dispatch(rp);
        mq_input_pointer_delta(rp, 0, &dx, &dy);
        CHECK(dx == 15.0F && dy == 2.0F);
        mq_input_end_frame(rp, 0);
        mq_input_destroy(rp);

        // 自由模式下无显式 dx/dy 的连续注入事件自动补算差分
        mq_input_set_pointer_lock(ml, 0);
        mq_input_begin_frame(ml, nullptr, 2);
        mq_input_event u1 = ev(MQ_INPUT_POINTER_MOVE, 10, 10);
        mq_input_event u2 = ev(MQ_INPUT_POINTER_MOVE, 30, 25);
        mq_input_inject(ml, &u1);
        mq_input_inject(ml, &u2);
        mq_input_dispatch(ml);
        mq_input_pointer_delta(ml, 0, &dx, &dy);
        // u1 相对上一帧位置(220,180) 或仅测下一帧：先建干净基线再测差分
        mq_input_end_frame(ml, 2);

        mq_input_begin_frame(ml, nullptr, 3);
        mq_input_event u3 = ev(MQ_INPUT_POINTER_MOVE, 42, 20);
        mq_input_inject(ml, &u3);
        mq_input_dispatch(ml);
        mq_input_pointer_delta(ml, 0, &dx, &dy);
        CHECK(dx == 12.0F && dy == -5.0F);
        mq_input_end_frame(ml, 3);

        mq_input_destroy(ml);
    }

    if (g_failures == 0) { std::print("input_test: all checks passed\n"); return 0; }
    std::print("input_test: {} failure(s)\n", g_failures);
    return 1;
}
