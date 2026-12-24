#include "maque/codegen/generator.hpp"

#include "maque/codegen/generators/abi_iface_gen.hpp"
#include "maque/codegen/generators/api_bindings_gen.hpp"
#include "maque/codegen/generators/comp_bindings_gen.hpp"
#include "maque/codegen/generators/control_events_gen.hpp"
#include "maque/codegen/generators/desc_gen.hpp"
#include "maque/codegen/generators/docs_gen.hpp"
#include "maque/codegen/generators/dts_gen.hpp"
#include "maque/codegen/generators/guest_sdk_gen.hpp"
#include "maque/codegen/generators/schema_json_gen.hpp"
#include "maque/codegen/generators/scn_schema_gen.hpp"
#include "maque/codegen/generators/types_gen.hpp"
#include "maque/codegen/thread_pool.hpp"
#include "maque/codegen/writer.hpp"

#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <unordered_set>

namespace maque::codegen {

Result<std::vector<GeneratedFile>> generate_all(const CodegenContext& ctx, unsigned jobs, ThreadPool* pool) {
    struct GenTask {
        size_t output_index;
        int weight; // higher weight runs earlier for optimal parallel load balance
        std::string rel_path;
        std::function<Result<std::string>()> fn;
    };

    std::vector<GenTask> tasks;
    tasks.reserve(64);
    auto add = [&](int weight, std::string rel_path, std::function<Result<std::string>()> fn) {
        size_t idx = tasks.size();
        tasks.push_back({idx, weight, std::move(rel_path), std::move(fn)});
    };
    auto add_ok = [&](int weight, std::string rel_path, std::function<std::string()> fn) {
        add(weight, std::move(rel_path), [f = std::move(fn)]() -> Result<std::string> { return f(); });
    };

    // Keep exact deterministic output list ordering matching parser.js L4790-4813.
    add_ok(50,  "maque_types.h",               [&] { return gen_types_header(ctx.namespaces); });
    add_ok(20,  "maque_desc.h",                [&] { return gen_desc_header(ctx.sorted_types); });
    add_ok(100, "maque_desc.cpp",              [&] { return gen_desc_source(ctx.sorted_types); });
    add_ok(95,  "maque_schema.json",           [&] { return gen_schema_json(ctx.namespaces, ctx.sorted_types, ctx.tree); });
    add_ok(85,  "scn.schema.json",             [&] { return gen_scn_json_schema(ctx.namespaces, ctx.sorted_types); });
    add_ok(25,  "maque_api.h",                 [&] { return gen_api_header(ctx.namespaces); });
    add   (55,  "maque_bindings.cpp",          [&] { return gen_bindings_source(ctx.namespaces); });
    add_ok(90,  "maque_component_bindings.cpp",[&] { return gen_component_bindings_source(ctx.sorted_types); });
    add_ok(70,  "maque.d.ts",                  [&] { return gen_typescript_dts(ctx.namespaces, ctx.sorted_types); });
    add_ok(15,  "maque_ifaces.h",              [&] { return gen_interfaces_header(ctx.interfaces); });
    add_ok(5,   "maque_bind.h",                []  { return gen_bind_header(); });
    add_ok(60,  "API.md",                      [&] { return gen_api_doc(ctx.namespaces, ctx.interfaces); });
    add_ok(45,  "TYPES.md",                    [&] { return gen_type_doc(ctx.sorted_types); });
    add_ok(15,  "maque_control.h",             [&] { return gen_control_header(ctx.namespaces); });
    add_ok(25,  "maque_control_gen.cpp",       [&] { return gen_control_source(ctx.namespaces); });
    add_ok(10,  "maque_events.h",              [&] { return gen_events_header(ctx.namespaces); });
    add   (15,  "maque_events_gen.cpp",        [&] { return gen_events_source(ctx.namespaces); });
    add_ok(30,  "maque_guest_api.h",           [&] { return gen_guest_api_header(ctx.namespaces); });
    add_ok(30,  "maque_guest_api_gen.cpp",     [&] { return gen_guest_api_source(ctx.namespaces); });
    add_ok(40,  "maque/script.hpp",            [&] { return gen_script_sdk_header(ctx.namespaces); });

    for (const auto& ns : ctx.namespaces) {
        if (!ns.module_abi.has_value()) continue;
        const ModuleAbiDef* mod = &(*ns.module_abi);
        add_ok(10, "abi/" + mod->module + ".h", [mod] { return gen_module_abi_header(*mod); });
    }

    std::vector<GeneratedFile> results(tasks.size());
    for (const auto& t : tasks) results[t.output_index].rel_path = t.rel_path;

    if (pool == nullptr && resolve_jobs(jobs) <= 1) {
        for (const auto& t : tasks) {
            auto r = t.fn();
            if (!r) return make_err(r.error());
            results[t.output_index].content = std::move(*r);
        }
        return results;
    }

    // Schedule heaviest tasks first (Longest Processing Time first) to minimize tail latency.
    std::vector<size_t> order(tasks.size());
    for (size_t i = 0; i < tasks.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return tasks[a].weight > tasks[b].weight;
    });

    std::mutex err_mtx;
    std::string first_err;
    auto run_one = [&](size_t k) {
        const auto& t = tasks[order[k]];
        auto r = t.fn();
        if (r) {
            results[t.output_index].content = std::move(*r);
        } else {
            std::lock_guard<std::mutex> lock(err_mtx);
            if (first_err.empty()) first_err = std::move(r.error());
        }
    };
    if (pool != nullptr) {
        pool->parallel_for(order.size(), run_one);
    } else {
        ThreadPool local_pool(jobs);
        local_pool.parallel_for(order.size(), run_one);
    }

    if (!first_err.empty()) return make_err(std::move(first_err));
    return results;
}

Result<WriteStats> write_generated_files(const std::filesystem::path& out_dir,
                                         const std::vector<GeneratedFile>& files,
                                         unsigned jobs,
                                         ThreadPool* pool) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(out_dir, ec);

    // Pre-create all parent directories once on the main thread (avoids redundant stat syscalls).
    std::unordered_set<std::string> created_dirs;
    for (const auto& f : files) {
        fs::path parent = (out_dir / f.rel_path).parent_path();
        if (created_dirs.insert(parent.generic_string()).second) {
            fs::create_directories(parent, ec);
        }
    }

    WriteStats stats;
    stats.total = files.size();
    std::atomic<size_t> written{0};
    std::mutex err_mtx;
    std::string first_err;
    auto write_one = [&](size_t idx) {
        auto r = write_file_if_changed(out_dir / files[idx].rel_path, files[idx].content);
        if (!r) {
            std::lock_guard<std::mutex> lock(err_mtx);
            if (first_err.empty()) first_err = std::move(r.error());
        } else if (*r) {
            written.fetch_add(1, std::memory_order_relaxed);
        }
    };
    if (pool != nullptr) {
        pool->parallel_for(files.size(), write_one);
    } else if (resolve_jobs(jobs) > 1 && files.size() > 1) {
        ThreadPool local_pool(jobs);
        local_pool.parallel_for(files.size(), write_one);
    } else {
        for (size_t i = 0; i < files.size(); ++i) write_one(i);
    }

    if (!first_err.empty()) return make_err(std::move(first_err));
    stats.written = written.load(std::memory_order_relaxed);
    stats.unchanged = stats.total - stats.written;
    return stats;
}

} // namespace maque::codegen
