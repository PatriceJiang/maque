#include "maque/codegen/common.hpp"
#include "maque/codegen/generator.hpp"
#include "maque/codegen/loader.hpp"
#include "maque/codegen/thread_pool.hpp"
#include "maque/codegen/validator.hpp"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace maque::codegen;

struct CliArgs {
    std::string schema;
    std::string out;
    bool check = false;
    bool help = false;
    bool timing = false;
    bool quiet = false;
    unsigned jobs = 0; // 0 = auto
};

Result<unsigned> parse_jobs_val(std::string_view sv) {
    unsigned v = 0;
    auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
        return make_err("invalid --jobs value \"" + std::string(sv) + "\"");
    }
    return v;
}

Result<CliArgs> parse_args(int argc, char** argv) {
    CliArgs args;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--check") {
            args.check = true;
        } else if (a == "--timing") {
            args.timing = true;
        } else if (a == "--quiet" || a == "-q") {
            args.quiet = true;
        } else if (a == "--schema") {
            if (i + 1 >= argc) return make_err("missing value for --schema");
            args.schema = argv[++i];
        } else if (a.starts_with("--schema=")) {
            args.schema = std::string(a.substr(9));
        } else if (a == "--out") {
            if (i + 1 >= argc) return make_err("missing value for --out");
            args.out = argv[++i];
        } else if (a.starts_with("--out=")) {
            args.out = std::string(a.substr(6));
        } else if (a == "--jobs" || a == "-j") {
            if (i + 1 >= argc) return make_err("missing value for --jobs");
            auto j = parse_jobs_val(argv[++i]);
            if (!j) return make_err(j.error());
            args.jobs = *j;
        } else if (a.starts_with("--jobs=")) {
            auto j = parse_jobs_val(a.substr(7));
            if (!j) return make_err(j.error());
            args.jobs = *j;
        } else if (a.starts_with("-j") && a.size() > 2) {
            auto j = parse_jobs_val(a.substr(2));
            if (!j) return make_err(j.error());
            args.jobs = *j;
        } else if (a == "-h" || a == "--help") {
            args.help = true;
        } else {
            return make_err("unknown argument \"" + std::string(a) + "\"");
        }
    }
    return args;
}

void print_help() {
    std::print(
        "usage: maque_codegen [--schema schema/ | <file>.yaml] [--out generated] [--check] [--jobs N] [--timing]\n"
        "  --schema <dir|file>  schema 目录（内含 schema.yaml 入口，默认 schema/）或单文件\n"
        "  --out <dir>          输出目录（默认 schema 同级的 generated/）\n"
        "  --check              只校验（import / 引用 / 布局 / 尺寸），不写文件\n"
        "  --jobs, -j <N>       并行工作线程数（0=自动，1=单线程）\n"
        "  --timing             打印各阶段微秒级耗时统计\n"
        "  --quiet, -q          减少标准输出（仅输出错误）\n");
}

double ms_since(std::chrono::steady_clock::time_point t0,
                std::chrono::steady_clock::time_point t1) noexcept {
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

} // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    using Clock = std::chrono::steady_clock;

    const auto t_start = Clock::now();

    auto parsed_args = parse_args(argc, argv);
    if (!parsed_args) {
        std::print(stderr, "error: {}\n", parsed_args.error());
        return 2;
    }
    const CliArgs& args = *parsed_args;

    if (args.help) {
        print_help();
        return 0;
    }

    std::error_code cwd_ec;
    fs::path schema_arg = args.schema.empty()
        ? (fs::current_path(cwd_ec) / "schema")
        : fs::path(args.schema);

    // Single reusable thread pool shared across load_yaml, generate, and write phases.
    ThreadPool pool(args.jobs);

    const auto t_load_begin = Clock::now();
    auto r_tree = load_schema(schema_arg, args.jobs, &pool);
    if (!r_tree) {
        std::print(stderr, "error: {}\n", r_tree.error());
        return 1;
    }
    SchemaTree tree = std::move(*r_tree);
    const auto t_load_end = Clock::now();

    auto r_ns = parse_schema_tree(tree);
    if (!r_ns) {
        std::print(stderr, "error: {}\n", r_ns.error());
        return 1;
    }
    std::vector<NamespaceDef> namespaces = std::move(*r_ns);
    const auto t_parse_end = Clock::now();

    std::vector<std::string> duplicate_errors;
    auto r_reg = build_registry(namespaces, &duplicate_errors);
    if (!r_reg) {
        std::print(stderr, "error: {}\n", r_reg.error());
        return 1;
    }
    const TypeRegistry& registry = *r_reg;
    assign_type_ids(namespaces);

    ValidationResult val = validate(namespaces, registry);
    std::vector<std::string> errors;
    errors.reserve(duplicate_errors.size() + val.errors.size() + 8);
    for (auto& e : duplicate_errors) errors.push_back(std::move(e));
    for (auto& e : val.errors) errors.push_back(std::move(e));
    for (auto& e : validate_type_ids(namespaces)) errors.push_back(std::move(e));

    ImportCheckResult imp = check_schema_imports(tree, namespaces);
    for (auto& e : imp.errors) errors.push_back(std::move(e));
    for (auto& w : imp.warnings) val.warnings.push_back(std::move(w));

    auto r_ifaces = parse_interfaces(tree);
    if (!r_ifaces) {
        std::print(stderr, "error: {}\n", r_ifaces.error());
        return 1;
    }
    std::vector<InterfaceDef> interfaces = std::move(*r_ifaces);
    for (auto& e : validate_interfaces(interfaces)) errors.push_back(std::move(e));

    const auto t_validate_end = Clock::now();

    for (const auto& w : val.warnings) {
        std::print(stderr, "warning: {}\n", w);
    }
    if (!val.size_mismatches.empty()) {
        std::print(stderr, "POD size mismatches (name | declared | computed):\n");
        for (const auto& m : val.size_mismatches) {
            std::print(stderr, "  {} | {} | {}\n", m.name, m.declared, m.computed);
        }
    }
    if (!errors.empty()) {
        for (const auto& e : errors) {
            std::print(stderr, "error: {}\n", e);
        }
        std::print(stderr, "\n{} error(s); generation aborted\n", errors.size());
        return 1;
    }

    if (args.check) {
        if (!args.quiet) {
            for (const auto& line : schema_file_summary(tree, namespaces)) {
                std::print("{}\n", line);
            }
            std::print("ok: {} type(s) across {} namespace(s), {} file(s) valid\n",
                       registry.by_fq.size(), namespaces.size(), tree.files.size());
        }
        if (args.timing) {
            const auto t_end = Clock::now();
            std::print(stderr,
                       "[timing] load_yaml={:.3f}ms parse_ir={:.3f}ms validate={:.3f}ms total={:.3f}ms\n",
                       ms_since(t_load_begin, t_load_end),
                       ms_since(t_load_end, t_parse_end),
                       ms_since(t_parse_end, t_validate_end),
                       ms_since(t_start, t_end));
        }
        return 0;
    }

    fs::path default_out = tree.dir_mode
        ? (tree.root_dir.parent_path() / "generated")
        : (tree.root_dir / "generated");
    std::error_code abs_ec;
    fs::path out_dir = fs::absolute(args.out.empty() ? default_out : fs::path(args.out), abs_ec).lexically_normal();

    auto types = sorted_types(namespaces);
    CodegenContext ctx{&tree, namespaces, interfaces, types};

    auto r_files = generate_all(ctx, args.jobs, &pool);
    if (!r_files) {
        std::print(stderr, "error: {}\n", r_files.error());
        return 1;
    }
    const auto t_gen_end = Clock::now();

    auto r_wstats = write_generated_files(out_dir, *r_files, args.jobs, &pool);
    if (!r_wstats) {
        std::print(stderr, "error: {}\n", r_wstats.error());
        return 1;
    }
    const auto t_write_end = Clock::now();

    if (!args.quiet) {
        std::print("generated {} type(s) -> {}\n", types.size(), out_dir.string());
        for (const auto& f : *r_files) {
            std::print("  {}\n", f.rel_path);
        }
    }
    if (args.timing) {
        std::print(stderr,
                   "[timing] load_yaml={:.3f}ms parse_ir={:.3f}ms validate={:.3f}ms "
                   "generate={:.3f}ms write={:.3f}ms total={:.3f}ms (files={} written={} unchanged={})\n",
                   ms_since(t_load_begin, t_load_end),
                   ms_since(t_load_end, t_parse_end),
                   ms_since(t_parse_end, t_validate_end),
                   ms_since(t_validate_end, t_gen_end),
                   ms_since(t_gen_end, t_write_end),
                   ms_since(t_start, t_write_end),
                   r_wstats->total, r_wstats->written, r_wstats->unchanged);
    }
    return 0;
}
