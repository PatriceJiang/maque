#include "maque/codegen/common.hpp"
#include "maque/codegen/generator.hpp"
#include "maque/codegen/generators/dts_gen.hpp"
#include "maque/codegen/generators/scn_schema_gen.hpp"
#include "maque/codegen/loader.hpp"
#include "maque/codegen/thread_pool.hpp"
#include "maque/codegen/type_expr.hpp"
#include "maque/codegen/validator.hpp"
#include "maque/codegen/writer.hpp"
#include "maque/codegen/yaml.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#if __has_include("maque_test_fs.h")
#  include "maque_test_fs.h"
#  define MAQUE_CODEGEN_HAS_TEST_FS 1
#endif

namespace fs = std::filesystem;
using namespace maque::codegen;

namespace {

struct TestState {
    int pass = 0;
    std::vector<std::string> fails;

    void check(std::string_view name, bool cond, std::string_view detail = {}) {
        if (cond) {
            ++pass;
            return;
        }
        std::string msg(name);
        if (!detail.empty()) {
            msg.append(" — ");
            msg.append(detail);
        }
        fails.push_back(std::move(msg));
    }

    template <typename T>
    void expect_err(std::string_view name, const Result<T>& res, std::string_view needle) {
        if (res.has_value()) {
            fails.push_back(std::string(name) + " — 期望报错，但没有");
            return;
        }
        check(name, res.error().find(needle) != std::string::npos, "实际: " + res.error());
    }
};

bool setup_tmp_root(const char* name, fs::path& out) {
#ifdef MAQUE_CODEGEN_HAS_TEST_FS
    return maque_test_setup_dir(name, out);
#else
    std::error_code ec;
    fs::path base = fs::current_path(ec) / "maque-test-tmp" / name;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);
    if (ec) return false;
    out = base;
    return true;
#endif
}

bool put_text(const fs::path& p, std::string_view text) {
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return out.good();
}

struct TempSchemaFactory {
    fs::path root;
    int seq = 0;

    fs::path make(const std::vector<std::pair<std::string, std::string>>& files) {
        fs::path dir = root / ("case-" + std::to_string(seq++));
        std::error_code ec;
        fs::create_directories(dir, ec);
        for (const auto& [rel, text] : files) {
            put_text(dir / rel, text);
        }
        return dir;
    }
};

struct RunPipelineResult {
    SchemaTree tree;
    std::vector<NamespaceDef> namespaces;
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
};

Result<RunPipelineResult> run_pipeline(const fs::path& schema_arg) {
    RunPipelineResult out;
    auto r_tree = load_schema(schema_arg, 1);
    if (!r_tree) return make_err(r_tree.error());
    out.tree = std::move(*r_tree);

    auto r_ns = parse_schema_tree(out.tree);
    if (!r_ns) return make_err(r_ns.error());
    out.namespaces = std::move(*r_ns);

    auto r_reg = build_registry(out.namespaces);
    if (!r_reg) return make_err(r_reg.error());

    assign_type_ids(out.namespaces);
    ValidationResult v = validate(out.namespaces, *r_reg);
    ImportCheckResult imp = check_schema_imports(out.tree, out.namespaces);
    out.errors = std::move(v.errors);
    for (auto& e : imp.errors) out.errors.push_back(std::move(e));
    out.warnings = std::move(v.warnings);
    for (auto& w : imp.warnings) out.warnings.push_back(std::move(w));
    return out;
}

bool contains_any(const std::vector<std::string>& list, std::string_view needle) {
    for (const auto& s : list) {
        if (s.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::string join_vec(const std::vector<std::string>& list, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < list.size(); ++i) {
        if (i > 0) out.append(sep);
        out.append(list[i]);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Suite 1: Core C++ module unit tests
// ---------------------------------------------------------------------------

void run_unit_suite(TestState& ts, const fs::path& tmp_root, const fs::path& data_dir) {
    // 1. common helpers
    ts.check("fnv1a32 deterministic", fnv1a32("math.Vec3") == fnv1a32("math.Vec3") && fnv1a32("math.Vec3") != 0u);
    ts.check("mangle replaces punctuation", mangle("render.MeshRenderer") == "render_MeshRenderer");
    ts.check("type_id_macro", type_id_macro("scn.Button") == "MQ_TID_SCN_BUTTON");
    ts.check("align_up", align_up(1, 4) == 4 && align_up(8, 4) == 8 && align_up(13, 8) == 16);
    ts.check("locale_compare case-insensitive primary",
             locale_compare("anim.AnimatedSprite", "anim.AnimParam") < 0 &&
             locale_compare("ui.Tabs", "ui.TabTransition") < 0);
    ts.check("format_js_number integer & -0",
             format_js_number(-0.0) == "0" && format_js_number(42.0) == "42");
    ts.check("format_js_number small decimals (0.0001 -> fixed, 1e-7 -> exp)",
             format_js_number(0.0001) == "0.0001" &&
             format_js_number(0.00001) == "0.00001" &&
             format_js_number(1e-7) == "1e-7" &&
             format_js_number(0.02) == "0.02",
             format_js_number(0.0001) + " / " + format_js_number(1e-7));

    // 2. YAML 1.2 parser
    {
        auto doc = parse_yaml_document(
            "# comment\n"
            "- namespace: test\n"
            "  version: 2\n"
            "  flag: true\n"
            "  yes_is_str: yes\n"
            "  hex_val: 0x10\n"
            "  flt_suffix: 0.0F\n"
            "  num_flt: 0.0001\n"
            "  empty_val:\n"
            "  single_q: '\"hello''s\"'\n"
            "  double_q: \"line1\\n\\u4E2D\\u6587\"\n"
            "  flow_implicit: { name, type: uint32_t }\n"
            "  code: |\n"
            "    int f() {\n"
            "        return 1;\n"
            "    }\n"
            "  strip_code: |-\n"
            "    abc\n"
            "  folded: >-\n"
            "    hello\n"
            "    world\n");
        ts.check("yaml root is seq", doc && doc->is_seq() && doc->as_seq().size() == 1);
        if (doc && doc->is_seq() && !doc->as_seq().empty()) {
            const auto& m = doc->as_seq()[0];
            ts.check("yaml string", m.find("namespace")->as_string() == "test");
            ts.check("yaml int", m.find("version")->is_int() && m.find("version")->as_int() == 2);
            ts.check("yaml bool", m.find("flag")->is_bool() && m.find("flag")->as_bool());
            ts.check("yaml 1.2 core schema: yes is string", m.find("yes_is_str")->is_string() && m.find("yes_is_str")->as_string() == "yes");
            ts.check("yaml hex int", m.find("hex_val")->is_int() && m.find("hex_val")->as_int() == 16);
            ts.check("yaml 0.0F is string", m.find("flt_suffix")->is_string() && m.find("flt_suffix")->as_string() == "0.0F");
            ts.check("yaml float 0.0001", m.find("num_flt")->is_float() && format_js_number(m.find("num_flt")->as_float()) == "0.0001");
            ts.check("yaml empty value is null", m.find("empty_val")->is_null());
            ts.check("yaml single-quoted escape", m.find("single_q")->as_string() == "\"hello's\"");
            ts.check("yaml double-quoted unicode escape", m.find("double_q")->as_string() == "line1\n中文");
            ts.check("yaml flow implicit null key",
                     m.find("flow_implicit")->find("name")->is_null() &&
                     m.find("flow_implicit")->find("type")->as_string() == "uint32_t");
            ts.check("yaml block literal |", m.find("code")->as_string() == "int f() {\n    return 1;\n}\n");
            ts.check("yaml block literal |-", m.find("strip_code")->as_string() == "abc");
            ts.check("yaml block folded >-", m.find("folded")->as_string() == "hello world");
        }

        auto repaired = parse_yaml_document("- { name: m, type: float[9] }\n- { name: kv, type: map<string,int32_t> }\n");
        ts.check("yaml repair unquoted float[9]",
                 repaired && repaired->is_seq() && repaired->as_seq()[0].find("type")->as_string() == "float[9]");
        ts.check("yaml repair unquoted map<K,V>",
                 repaired && repaired->is_seq() && repaired->as_seq()[1].find("type")->as_string() == "map<string,int32_t>");
    }

    // 3. Type expression parser
    {
        auto t1 = parse_type_expr("float[9]");
        ts.check("type_expr float[9]", t1 && t1->cat == TypeNode::Cat::ArrayFixed && t1->count == 9 &&
                 t1->elem->cat == TypeNode::Cat::Scalar && t1->elem->name == "float");

        auto t2 = parse_type_expr("map<string, optional<math.Vec3>[]>");
        ts.check("type_expr nested map/optional/dyn",
                 t2 && t2->cat == TypeNode::Cat::Map &&
                 t2->key->cat == TypeNode::Cat::String &&
                 t2->value->cat == TypeNode::Cat::ArrayDyn &&
                 t2->value->elem->cat == TypeNode::Cat::Optional &&
                 t2->value->elem->inner->cat == TypeNode::Cat::Named &&
                 t2->value->elem->inner->name == "math.Vec3");

        auto t3 = parse_type_expr("asset_ref<Texture>");
        ts.check("type_expr asset_ref<T>",
                 t3 && t3->cat == TypeNode::Cat::AssetRef && t3->inner && t3->inner->name == "Texture");

        ts.expect_err("type_expr zero array length", parse_type_expr("float[0]"), "> 0");
        ts.expect_err("type_expr trailing token", parse_type_expr("float int32_t"), "trailing");
        ts.expect_err("type_expr bad char", parse_type_expr("float@"), "tokenize");
    }

    // 4. Writer (JsonWriter + idempotent write_file_if_changed)
    {
        StringBuilder sb;
        JsonWriter jw(sb);
        jw.begin_object();
        jw.key("empty_obj"); jw.begin_object(); jw.end_object();
        jw.key("empty_arr"); jw.begin_array(); jw.end_array();
        jw.kv_str("text", "a\"b\\c\n中文");
        jw.kv_double("d", 0.0001);
        jw.end_object();
        const std::string expected =
            "{\n"
            "  \"empty_obj\": {},\n"
            "  \"empty_arr\": [],\n"
            "  \"text\": \"a\\\"b\\\\c\\n中文\",\n"
            "  \"d\": 0.0001\n"
            "}";
        ts.check("JsonWriter matches JSON.stringify(x,null,2)", sb.str() == expected, sb.str());

        fs::path target = tmp_root / "idemp_test.txt";
        auto w1 = write_file_if_changed(target, "hello\n");
        auto w2 = write_file_if_changed(target, "hello\n");
        auto w3 = write_file_if_changed(target, "world!\n");
        ts.check("write_file_if_changed idempotent", w1 && *w1 && w2 && !*w2 && w3 && *w3);
        auto content = read_file_binary(target);
        ts.check("write_file_if_changed content", content && *content == "world!\n");
    }

    // 5. Validator rules
    {
        auto doc = parse_yaml_document(
            "- namespace: bad\n"
            "  version: 1\n"
            "  class_list:\n"
            "    - struct: WrongSize\n"
            "      size: 16\n"
            "      fields:\n"
            "        - { name: a, type: float }\n"
            "        - { name: a, type: float }\n"
            "    - struct: NonPodSized\n"
            "      size: 8\n"
            "      fields:\n"
            "        - { name: s, type: string }\n"
            "    - enum: BadEnum\n"
            "      underlying: float\n"
            "      values:\n"
            "        - { name: A, value: 0 }\n"
            "        - { name: B, value: 0 }\n");
        ts.check("validator fixture yaml valid", doc.has_value());
        if (doc) {
            auto nss = parse_schema_document(*doc);
            ts.check("validator fixture parsed", nss.has_value());
            if (nss) {
                auto reg = build_registry(*nss);
                ts.check("validator fixture registry", reg.has_value());
                if (reg) {
                    assign_type_ids(*nss);
                    auto v = validate(*nss, *reg);
                    ts.check("validator detects POD size mismatch",
                             v.size_mismatches.size() == 1 && v.size_mismatches[0].computed == 8);
                    ts.check("validator detects duplicate field", contains_any(v.errors, "duplicate field"));
                    ts.check("validator detects non-POD size", contains_any(v.errors, "is not POD"));
                    ts.check("validator detects duplicate enum value", contains_any(v.errors, "duplicate enum value"));
                    ts.check("validator detects non-integer enum underlying", contains_any(v.errors, "non-integer underlying"));
                }
            }
        }
    }

    // 6. Multi-thread determinism (-j 1 vs -j 8) + byte-for-byte identity against tracked generated/
    if (!data_dir.empty() && fs::exists(data_dir / "schema") && fs::exists(data_dir / "generated")) {
        auto tree1 = load_schema(data_dir / "schema", 1);
        ts.check("real schema load", tree1.has_value(), tree1 ? "" : tree1.error());
        if (!tree1) return;
        auto nss1 = parse_schema_tree(*tree1);
        ts.check("real schema parse", nss1.has_value(), nss1 ? "" : nss1.error());
        if (!nss1) return;
        auto reg1 = build_registry(*nss1);
        ts.check("real schema registry", reg1.has_value());
        if (!reg1) return;
        assign_type_ids(*nss1);
        auto val1 = validate(*nss1, *reg1);
        auto ifaces1 = parse_interfaces(*tree1);
        ts.check("real schema interfaces", ifaces1.has_value());
        if (!ifaces1) return;
        auto types1 = sorted_types(*nss1);
        ts.check("real schema validate passes", val1.errors.empty(), join_vec(val1.errors, " | "));

        CodegenContext ctx{&(*tree1), *nss1, *ifaces1, types1};
        auto out_1t = generate_all(ctx, 1);
        ThreadPool pool(8);
        auto out_8t = generate_all(ctx, 8, &pool);
        ts.check("1T vs 8T generate ok", out_1t.has_value() && out_8t.has_value());
        if (out_1t && out_8t) {
            ts.check("1T vs 8T file count equal", out_1t->size() == out_8t->size() && out_1t->size() >= 40);
            bool all_same = (out_1t->size() == out_8t->size());
            for (size_t i = 0; i < out_1t->size() && all_same; ++i) {
                if ((*out_1t)[i].rel_path != (*out_8t)[i].rel_path ||
                    (*out_1t)[i].content != (*out_8t)[i].content) {
                    all_same = false;
                }
            }
            ts.check("1T vs 8T outputs byte-identical", all_same);

            size_t tracked_diffs = 0;
            for (const auto& f : *out_8t) {
                auto tracked = read_file_binary(data_dir / "generated" / f.rel_path);
                if (!tracked || *tracked != f.content) ++tracked_diffs;
            }
            ts.check("all 49 generated outputs match tracked generated/ byte-for-byte",
                     tracked_diffs == 0, std::to_string(tracked_diffs) + " file(s) differ");
        }
    }
}

// ---------------------------------------------------------------------------
// Suite 2: schema_imports (full C++ port of tests/schema_import_test.js)
// ---------------------------------------------------------------------------

void run_schema_imports_suite(TestState& ts, const fs::path& tmp_root) {
    TempSchemaFactory factory{tmp_root / "imports", 0};

    const std::string kVec =
        "- namespace: math\n"
        "  version: 1\n"
        "  class_list:\n"
        "    - struct: Vec3\n"
        "      size: 12\n"
        "      fields:\n"
        "        - { name: x, type: float, default: 0.0F }\n"
        "        - { name: y, type: float, default: 0.0F }\n"
        "        - { name: z, type: float, default: 0.0F }\n";
    const std::string kSprite =
        "- imports: [../vec.yaml]\n"
        "- namespace: render\n"
        "  version: 1\n"
        "  class_list:\n"
        "    - struct: Sprite\n"
        "      fields:\n"
        "        - { name: pos, type: math.Vec3 }\n";

    // 1. Post-order merge
    {
        auto dir = factory.make({
            {"schema.yaml", "- imports: [render/sprite.yaml]\n"},
            {"render/sprite.yaml", kSprite},
            {"vec.yaml", kVec},
        });
        auto r = run_pipeline(dir);
        ts.check("基础 schema 解析成功", r.has_value(), r ? "" : r.error());
        if (r) {
            std::vector<std::string> ns_names, file_rels;
            for (const auto& n : r->namespaces) ns_names.push_back(n.name);
            for (const auto& f : r->tree.files) file_rels.push_back(f.rel);

            ts.check("后序合并（依赖在前）", join_vec(ns_names, ",") == "math,render", join_vec(ns_names, ","));
            ts.check("files 顺序 = 合并顺序",
                     join_vec(file_rels, ",") == "vec.yaml,render/sprite.yaml,schema.yaml",
                     join_vec(file_rels, ","));
            ts.check("来源标注（namespace）", r->namespaces[1].source == "render/sprite.yaml", r->namespaces[1].source);
            ts.check("来源标注（类型）", r->namespaces[1].types[0]->source == "render/sprite.yaml");
            ts.check("无错误", r->errors.empty(), join_vec(r->errors, " | "));
            ts.check("无未使用 import 告警", r->warnings.empty(), join_vec(r->warnings, " | "));
        }

        auto d2 = factory.make({
            {"schema.yaml", "- imports: [a.yaml, b.yaml]\n"},
            {"a.yaml", "- imports: [common.yaml]\n- namespace: na\n  version: 1\n  class_list:\n    - struct: A\n      fields: [{ name, type: uint32_t }]\n"},
            {"b.yaml", "- imports: [common.yaml]\n- namespace: nb\n  version: 1\n  class_list:\n    - struct: B\n      fields: [{ name, type: uint32_t }]\n"},
            {"common.yaml", "- namespace: nc\n  version: 1\n  class_list:\n    - struct: C\n      fields: [{ name, type: uint32_t }]\n"},
        });
        auto r2 = run_pipeline(d2);
        std::vector<std::string> ns2;
        if (r2) for (const auto& n : r2->namespaces) ns2.push_back(n.name);
        ts.check("deps 去重（菱形）", r2 && join_vec(ns2, ",") == "nc,na,nb", join_vec(ns2, ","));
    }

    // 2. Cross-file namespace extension
    {
        auto dir = factory.make({
            {"schema.yaml", "- imports: [a.yaml, b.yaml]\n"},
            {"a.yaml", "- namespace: shared\n  version: 1\n  class_list:\n    - struct: A\n      fields: [{ name, type: uint32_t }]\n"},
            {"b.yaml", "- namespace: shared\n  version: 1\n  class_list:\n    - struct: B\n      fields: [{ name, type: uint32_t }]\n"},
        });
        auto r = run_pipeline(dir);
        ts.check("扩展 namespace", r && r->namespaces.size() == 1 && r->namespaces[0].types.size() == 2);
        ts.check("扩展后无错误", r && r->errors.empty(), r ? join_vec(r->errors, " | ") : r.error());

        auto bad = factory.make({
            {"schema.yaml", "- imports: [a.yaml, b.yaml]\n"},
            {"a.yaml", "- namespace: shared\n  version: 1\n"},
            {"b.yaml", "- namespace: shared\n  version: 2\n"},
        });
        ts.expect_err("扩展 namespace 版本不一致 → 报错", run_pipeline(bad), "版本不一致");
    }

    // 3. Single-file legacy mode + standalone parse_schema_document
    {
        auto dir = factory.make({{"legacy.yaml", kVec}});
        auto r = run_pipeline(dir / "legacy.yaml");
        ts.check("单文件模式", r && r->namespaces.size() == 1 && r->namespaces[0].name == "math");
        auto doc = parse_yaml_document("- namespace: x\n  class_list: []\n");
        auto parsed = doc ? parse_schema_document(*doc) : Result<std::vector<NamespaceDef>>(make_err("yaml"));
        ts.check("parse_schema_document 直调（无来源）", parsed && parsed->size() == 1);
    }

    // 4. Hard validation checks
    {
        auto missing = factory.make({{"schema.yaml", "- imports: [nope.yaml]\n"}});
        ts.expect_err("import 不存在 → 报错", run_pipeline(missing), "import 的文件不存在");

        auto cycle = factory.make({
            {"schema.yaml", "- imports: [a.yaml]\n"},
            {"a.yaml", "- imports: [b.yaml]\n"},
            {"b.yaml", "- imports: [a.yaml]\n"},
        });
        ts.expect_err("import 成环 → 报错", run_pipeline(cycle), "import 成环");

        auto escape = factory.make({
            {"schema.yaml", "- imports: [../outside.yaml]\n"},
            {"sub/x.yaml", kVec},
        });
        put_text(escape.parent_path() / "outside.yaml", kVec);
        ts.expect_err("import 越出根目录 → 报错", run_pipeline(escape), "越出 schema 根目录");

        auto dup = factory.make({
            {"schema.yaml", "- imports: [a.yaml]\n"},
            {"a.yaml", "- namespace: math\n  version: 1\n  class_list: []\n- namespace: math\n  version: 1\n  class_list: []\n"},
        });
        ts.expect_err("同一文件重复 namespace → 报错", run_pipeline(dup), "在同一文件内重复声明");

        auto orphan = factory.make({
            {"schema.yaml", "- imports: [a.yaml]\n"},
            {"a.yaml", "- namespace: na\n  version: 1\n"},
            {"dead.yaml", kVec},
        });
        auto orphan_run = run_pipeline(orphan);
        ts.check("目录内死文件 → 报错", orphan_run && contains_any(orphan_run->errors, "未被 import 覆盖"),
                 orphan_run ? join_vec(orphan_run->errors, " | ") : orphan_run.error());

        auto bad_entry = factory.make({{"schema.yaml", "- 42\n"}});
        ts.expect_err("条目不是映射 → 报错", run_pipeline(bad_entry), "顶层条目必须是");

        auto no_entry = factory.make({{"a.yaml", kVec}});
        ts.expect_err("目录缺入口 → 报错", run_pipeline(no_entry), "缺少入口文件 schema.yaml");

        auto no_imports = factory.make({{"x.yaml", "- imports: nope\n"}});
        ts.expect_err("imports 非数组 → 报错", run_pipeline(no_imports / "x.yaml"), "imports 必须是路径数组");
    }

    // 5. Structural dependency closure checks
    {
        auto good = factory.make({
            {"schema.yaml", "- imports: [render.yaml]\n"},
            {"math.yaml", kVec},
            {"render.yaml", "- imports: [math.yaml]\n- namespace: render\n  version: 1\n  class_list:\n    - struct: Sprite\n      fields: [{ name: pos, type: math.Vec3 }]\n"},
        });
        auto rg = run_pipeline(good);
        ts.check("覆盖到的结构依赖通过", rg && rg->errors.empty(), rg ? join_vec(rg->errors, " | ") : rg.error());

        auto bad = factory.make({
            {"schema.yaml", "- imports: [render.yaml, math.yaml]\n"},
            {"math.yaml", kVec},
            {"render.yaml", "- namespace: render\n  version: 1\n  class_list:\n    - struct: Sprite\n      fields: [{ name: pos, type: math.Vec3 }]\n"},
        });
        auto rb = run_pipeline(bad);
        ts.check("未 import 的结构依赖 → 报错", rb && contains_any(rb->errors, "不在 import 闭包内"),
                 rb ? join_vec(rb->errors, " | ") : rb.error());
        ts.check("报错含可复制的 import 建议", rb && contains_any(rb->errors, "imports 中加入 \"./math.yaml\""),
                 rb ? join_vec(rb->errors, " | ") : rb.error());

        auto transitive = factory.make({
            {"schema.yaml", "- imports: [render.yaml]\n"},
            {"math.yaml", kVec},
            {"mid.yaml", "- imports: [math.yaml]\n"},
            {"render.yaml", "- imports: [mid.yaml]\n- namespace: render\n  version: 1\n  class_list:\n    - struct: Sprite\n      fields: [{ name: pos, type: math.Vec3 }]\n"},
        });
        auto rt = run_pipeline(transitive);
        ts.check("传递闭包算覆盖", rt && rt->errors.empty(), rt ? join_vec(rt->errors, " | ") : rt.error());
    }

    // 6. Unused import warning
    {
        auto dir = factory.make({
            {"schema.yaml", "- imports: [render.yaml]\n"},
            {"math.yaml", kVec},
            {"render.yaml", "- imports: [math.yaml]\n- namespace: render\n  version: 1\n  class_list:\n    - struct: Sprite\n      fields: [{ name: hp, type: uint32_t }]\n"},
        });
        auto r = run_pipeline(dir);
        ts.check("未使用 import 无硬错误", r && r->errors.empty(), r ? join_vec(r->errors, " | ") : r.error());
        ts.check("未使用 import → 告警", r && contains_any(r->warnings, "未被使用"),
                 r ? join_vec(r->warnings, " | ") : r.error());
    }

    // 7. api_list type & ABI limit checks (fail closed)
    {
        auto bytes_doc = parse_yaml_document(
            "- namespace: codec\n"
            "  version: 1\n"
            "  api_list:\n"
            "    - fn: compress\n"
            "      args: [{ name: data, type: bytes }, { name: level, type: int32_t }]\n"
            "      returns: bytes\n");
        auto bytes_ns = bytes_doc ? parse_schema_document(*bytes_doc)
                                  : Result<std::vector<NamespaceDef>>(make_err("yaml"));
        ts.check("bytes API 可解析",
                 bytes_ns && (*bytes_ns)[0].apis[0].returns == "bytes" &&
                 (*bytes_ns)[0].apis[0].args[0].type == "bytes");

        auto bad_arg_doc = parse_yaml_document(
            "- namespace: bad\n  api_list:\n    - fn: f\n      args: [{ name: x, type: ArrayBuffer }]\n      returns: void\n");
        ts.expect_err("未知 API 参数类型 → 报错", parse_schema_document(*bad_arg_doc), "unsupported api arg type");

        auto dup_arg_doc = parse_yaml_document(
            "- namespace: bad\n  api_list:\n    - fn: f\n      args: [{ name: x, type: float }, { name: x, type: float }]\n");
        ts.expect_err("重复 API 参数名 → 报错", parse_schema_document(*dup_arg_doc), "duplicate api arg");

        std::string y = "- namespace: bad\n  api_list:\n    - fn: f\n      args:\n";
        for (int i = 0; i < 17; ++i) y += "        - { name: x" + std::to_string(i) + ", type: float }\n";
        auto too_many_doc = parse_yaml_document(y);
        ts.expect_err("API 参数超过 16 个 → 报错", parse_schema_document(*too_many_doc), "script ABI limit is 16");
    }
}

// ---------------------------------------------------------------------------
// Suite 3: scn_schema (full C++ port of tests/scn_schema_test.js)
// ---------------------------------------------------------------------------

void run_scn_schema_suite(TestState& ts, const fs::path& data_dir) {
    auto r_tree = load_schema(data_dir / "schema");
    ts.check("load schema", r_tree.has_value());
    if (!r_tree) return;
    auto r_ns = parse_schema_tree(*r_tree);
    ts.check("parse schema", r_ns.has_value());
    if (!r_ns) return;
    auto r_reg = build_registry(*r_ns);
    ts.check("build registry", r_reg.has_value());
    if (!r_reg) return;

    auto& namespaces = *r_ns;
    const auto& registry = *r_reg;
    assign_type_ids(namespaces);
    auto val = validate(namespaces, registry);
    ts.check("schema 自身校验通过", val.errors.empty(), join_vec(val.errors, " | "));

    auto types = sorted_types(namespaces);
    std::string raw_text = gen_scn_json_schema(namespaces, types);
    auto tracked_res = read_file_binary(data_dir / "generated" / "scn.schema.json");
    ts.check("generated/scn.schema.json 与 gen_scn_json_schema 输出一致",
             tracked_res && raw_text == *tracked_res);

    auto r_schema = parse_yaml_document(raw_text);
    ts.check("scn.schema.json 可解析", r_schema.has_value(), r_schema ? "" : r_schema.error());
    if (!r_schema) return;
    const YamlValue& schema = *r_schema;

    ts.check("Draft-07 $schema",
             schema.find("$schema") && schema.find("$schema")->as_string() == "http://json-schema.org/draft-07/schema#");
    ts.check("顶层 type=object", schema.find("type") && schema.find("type")->as_string() == "object");
    ts.check("顶层 additionalProperties=false",
             schema.find("additionalProperties") && !schema.find("additionalProperties")->as_bool());

    const auto* root_props = schema.find("properties");
    ts.check("顶层允许 $schema 与 entities", root_props && root_props->has("$schema") && root_props->has("entities"));

    // 1. scn.Scene non-transient coverage
    auto scene_it = registry.by_fq.find("scn.Scene");
    ts.check("存在 scn.Scene", scene_it != registry.by_fq.end());
    if (scene_it != registry.by_fq.end() && root_props) {
        for (const auto& f : scene_it->second->fields) {
            if (f.attr_bool("transient")) {
                ts.check("scn.Scene transient 字段排除: " + f.name, !root_props->has(f.name));
            } else {
                ts.check("scn.Scene 字段存在: " + f.name, root_props->has(f.name));
            }
        }
    }

    const auto* defs = schema.find("definitions");
    ts.check("存在 definitions", defs != nullptr && defs->is_map());
    if (!defs) return;

    // 2. Entity fields aligned with loader.cpp
    const auto* ent = defs->find("Entity");
    if (ent && ent->find("properties")) {
        std::vector<std::string> ent_keys;
        for (const auto& [k, _] : ent->find("properties")->as_map()) ent_keys.push_back(k);
        std::sort(ent_keys.begin(), ent_keys.end());
        ts.check("Entity 字段对齐 loader.cpp",
                 join_vec(ent_keys, ",") == "children,components,name,name_prefix,parent,source",
                 join_vec(ent_keys, ","));
        ts.check("Entity additionalProperties=false",
                 ent->find("additionalProperties") && !ent->find("additionalProperties")->as_bool());
    }

    // 3. All $ref targets exist
    std::vector<std::string> broken_refs;
    auto scan_refs = [&](auto& self, const YamlValue& node, const std::string& loc) -> void {
        if (node.is_seq()) {
            for (size_t i = 0; i < node.as_seq().size(); ++i) {
                self(self, node.as_seq()[i], loc + "[" + std::to_string(i) + "]");
            }
            return;
        }
        if (node.is_map()) {
            if (const auto* r = node.find("$ref"); r && r->is_string()) {
                const std::string& rs = r->as_string();
                const std::string pfx = "#/definitions/";
                if (!rs.starts_with(pfx) || !defs->has(rs.substr(pfx.size()))) {
                    broken_refs.push_back(loc + " -> " + rs);
                }
            }
            for (const auto& [k, v] : node.as_map()) {
                self(self, v, loc + "." + k);
            }
        }
    };
    scan_refs(scan_refs, schema, "$");
    ts.check("所有 $ref 均有效", broken_refs.empty(), join_vec(broken_refs, ", "));

    // 4. ComponentTypeName & namespace dispatch completeness
    std::vector<const TypeDef*> all_structs;
    for (const TypeDef* t : types) {
        if (t->kind == TypeDef::Kind::Struct && t->fq_name != "scn.Scene") all_structs.push_back(t);
    }
    const auto* ctn = defs->find("ComponentTypeName");
    size_t comp_count = (ctn && ctn->find("enum")) ? ctn->find("enum")->as_seq().size() : 0;
    ts.check("ComponentTypeName 数量 = 非 scn.Scene struct 数",
             comp_count == all_structs.size(),
             std::to_string(comp_count) + " vs " + std::to_string(all_structs.size()));

    auto collect_targets = [&](const YamlValue* root_node) {
        std::unordered_set<std::string> targets;
        auto walk = [&](auto& self, const YamlValue* n) -> void {
            if (!n || !n->is_map()) return;
            if (const auto* th = n->find("then"); th && th->is_map()) {
                if (const auto* r = th->find("$ref"); r && r->is_string()) {
                    const std::string pfx = "#/definitions/";
                    if (r->as_string().starts_with(pfx)) {
                        std::string def_name = r->as_string().substr(pfx.size());
                        if (def_name.starts_with("dispatch.")) self(self, defs->find(def_name));
                        else targets.insert(std::move(def_name));
                    }
                }
                if (const auto* ao = th->find("allOf"); ao && ao->is_seq()) {
                    for (const auto& item : ao->as_seq()) self(self, &item);
                }
            }
            if (const auto* ao = n->find("allOf"); ao && ao->is_seq()) {
                for (const auto& item : ao->as_seq()) self(self, &item);
            }
        };
        walk(walk, root_node);
        return targets;
    };

    auto dollar_targets = collect_targets(defs->find("ComponentByDollarType"));
    auto type_targets = collect_targets(defs->find("ComponentByType"));
    std::vector<std::string> missing_dollar, missing_type;
    for (const TypeDef* t : all_structs) {
        bool own_type = std::any_of(t->fields.begin(), t->fields.end(), [](const FieldDef& f) {
            return !f.attr_bool("transient") && f.name == "type";
        });
        if (!dollar_targets.contains("component." + t->fq_name)) missing_dollar.push_back(t->fq_name);
        std::string exp = own_type ? ("component." + t->fq_name + ".legacy") : ("component." + t->fq_name);
        if (!type_targets.contains(exp)) missing_type.push_back(t->fq_name);
    }
    ts.check("$type 派发覆盖全部组件", missing_dollar.empty(), join_vec(missing_dollar, ", "));
    ts.check("type 派发覆盖全部组件", missing_type.empty(), join_vec(missing_type, ", "));

    // 5. render.Light
    const auto* light_def = defs->find("component.render.Light");
    const auto* light_leg = defs->find("component.render.Light.legacy");
    ts.check("render.Light $type 定义存在且保留自身 type 字段",
             light_def && light_def->find("properties") &&
             light_def->find("properties")->find("$type") &&
             light_def->find("properties")->find("$type")->find("const")->as_string() == "render.Light" &&
             light_def->find("properties")->has("type"));
    ts.check("render.Light.legacy 定义存在且 type 约束为 const \"render.Light\"",
             light_leg && light_leg->find("properties") &&
             light_leg->find("properties")->find("type") &&
             light_leg->find("properties")->find("type")->find("const")->as_string() == "render.Light" &&
             !light_leg->find("properties")->has("$type"));

    // 6. scn.Label
    const auto* label_def = defs->find("component.scn.Label");
    ts.check("scn.Label 禁止同时出现 $type 与 type",
             label_def && label_def->find("not") && label_def->find("not")->find("required") &&
             label_def->find("not")->find("required")->as_seq().size() == 2);
    ts.check("scn.Label 排除 transient 字段 text_w/fit_font_size",
             label_def && !label_def->find("properties")->has("text_w") &&
             !label_def->find("properties")->has("fit_font_size"));
    ts.check("scn.Label 包含非 transient 字段 text/align/font_size",
             label_def && label_def->find("properties")->has("text") &&
             label_def->find("properties")->has("align") &&
             label_def->find("properties")->has("font_size"));

    // 7. ui.Align 3-branch mutual exclusion
    const auto* align_def = defs->find("type.ui.Align");
    ts.check("ui.Align 为三分支 oneOf",
             align_def && align_def->find("oneOf") && align_def->find("oneOf")->as_seq().size() == 3);
    if (align_def && align_def->find("oneOf") && align_def->find("oneOf")->as_seq().size() == 3) {
        const auto& oo = align_def->find("oneOf")->as_seq();
        bool has0 = false, has1 = false;
        for (const auto& v : oo[0].find("enum")->as_seq()) {
            if (v.as_int() == 0) has0 = true;
            if (v.as_int() == 1) has1 = true;
        }
        ts.check("ui.Align 整数分支含 0,1", oo[0].find("type")->as_string() == "integer" && has0 && has1);

        std::unordered_set<std::string> short_set, qual_set;
        for (const auto& v : oo[1].find("enum")->as_seq()) short_set.insert(v.as_string());
        for (const auto& v : oo[2].find("enum")->as_seq()) qual_set.insert(v.as_string());
        ts.check("ui.Align 短名分支含 Begin/Center", short_set.contains("Begin") && short_set.contains("Center"));
        ts.check("ui.Align 限定名分支含 Align::Center 与 ui::Align::Center",
                 qual_set.contains("Align::Center") && qual_set.contains("ui::Align::Center"));
        bool overlap = false;
        for (const auto& s : short_set) if (qual_set.contains(s)) overlap = true;
        ts.check("ui.Align 短名与限定名分支严格互斥", !overlap);
    }

    // 8. char[64]
    const auto* name_def = defs->find("type.scene.Name");
    bool name_ok = false;
    if (name_def && name_def->find("properties") && name_def->find("properties")->find("value")) {
        const auto* oo = name_def->find("properties")->find("value")->find("oneOf");
        if (oo && oo->is_seq()) {
            bool has_str = false, has_arr = false;
            for (const auto& branch : oo->as_seq()) {
                if (branch.find("type") && branch.find("type")->as_string() == "string") has_str = true;
                if (branch.find("type") && branch.find("type")->as_string() == "array" &&
                    branch.find("maxItems") && branch.find("maxItems")->as_int() == 64) has_arr = true;
            }
            name_ok = has_str && has_arr;
        }
    }
    ts.check("scene.Name.value (char[64]) 允许字符串或整数数组", name_ok);

    // 9. Minimal schema without scn.Scene
    {
        auto min_doc = parse_yaml_document(
            "- namespace: demo\n"
            "  version: 1\n"
            "  class_list:\n"
            "    - struct: Item\n"
            "      fields: [{ name: x, type: float, default: 1.5F }]\n");
        auto min_ns = parse_schema_document(*min_doc);
        auto min_reg = build_registry(*min_ns);
        assign_type_ids(*min_ns);
        (void)validate(*min_ns, *min_reg);
        auto min_types = sorted_types(*min_ns);
        auto min_schema = parse_yaml_document(gen_scn_json_schema(*min_ns, min_types));
        ts.check("最小 schema（无 scn.Scene）安全生成",
                 min_schema && min_schema->find("type")->as_string() == "object" &&
                 min_schema->find("properties")->has("entities") &&
                 min_schema->find("definitions")->find("ComponentTypeName")->find("enum")->as_seq()[0].as_string() == "demo.Item");
    }
}

// ---------------------------------------------------------------------------
// Suite 4: dts_schema (full C++ port of tests/dts_test.js)
// ---------------------------------------------------------------------------

void run_dts_schema_suite(TestState& ts, const fs::path& tmp_root, const fs::path& data_dir) {
    auto r_tree = load_schema(data_dir / "schema");
    ts.check("load schema", r_tree.has_value());
    if (!r_tree) return;
    auto r_ns = parse_schema_tree(*r_tree);
    ts.check("parse schema", r_ns.has_value());
    if (!r_ns) return;
    auto r_reg = build_registry(*r_ns);
    ts.check("build registry", r_reg.has_value());
    if (!r_reg) return;

    auto& namespaces = *r_ns;
    assign_type_ids(namespaces);
    auto val = validate(namespaces, *r_reg);
    ts.check("schema 校验通过", val.errors.empty(), join_vec(val.errors, " | "));

    auto types = sorted_types(namespaces);
    std::string dts = gen_typescript_dts(namespaces, types);
    fs::path generated_path = data_dir / "generated" / "maque.d.ts";
    auto tracked = read_file_binary(generated_path);
    ts.check("generated/maque.d.ts 与 gen_typescript_dts 输出逐字节一致", tracked && dts == *tracked);

    int struct_count = 0, enum_count = 0;
    for (const auto& ns : namespaces) {
        for (const auto& t : ns.types) {
            if (t->kind == TypeDef::Kind::Struct) {
                ++struct_count;
                ts.check("MaqueComponentMap 含 " + t->fq_name,
                         dts.find("\"" + t->fq_name + "\": " + t->fq_name + ";") != std::string::npos);
                ts.check("含活接口 " + t->fq_name,
                         dts.find("interface " + t->name + " extends MaqueComponent {") != std::string::npos);
                ts.check("含快照接口 " + t->fq_name + "Data",
                         dts.find("interface " + t->name + "Data {") != std::string::npos);
                ts.check("含输入类型 " + t->fq_name + "Like",
                         dts.find("type " + t->name + "Like =") != std::string::npos);
            } else if (t->kind == TypeDef::Kind::Enum) {
                ++enum_count;
                ts.check("含枚举 " + t->fq_name, dts.find("enum " + t->name + " {") != std::string::npos);
            }
        }
    }
    ts.check("struct 数量正常", struct_count >= 140, "got " + std::to_string(struct_count));
    ts.check("enum 数量正常", enum_count >= 120, "got " + std::to_string(enum_count));

    for (std::string_view c : {"vec2", "vec3", "vec4", "color", "rgba", "quat", "rect"}) {
        ts.check("全局构造器 " + std::string(c),
                 dts.find("declare function " + std::string(c) + "(") != std::string::npos);
        ts.check("math." + std::string(c) + " 构造器",
                 dts.find("  function " + std::string(c) + "(") != std::string::npos);
    }

    ts.check("node_add_component 泛型重载",
             dts.find("declare function node_add_component<K extends MaqueComponentTypeName>(id: number, type: K): MaqueComponentMap[K] | null;") != std::string::npos);
    ts.check("node_get_component 泛型重载",
             dts.find("declare function node_get_component<K extends MaqueComponentTypeName>(id: number, type: K): MaqueComponentMap[K] | null;") != std::string::npos);
    ts.check("readonly 标量 ParticleField3D.count",
             dts.find("readonly count: number;") != std::string::npos);
    ts.check("readonly 嵌套结构 MaqueReadonly<math.Vec3>",
             dts.find("readonly linear_velocity: MaqueReadonly<math.Vec3>;") != std::string::npos);

    for (const auto& ns : namespaces) {
        for (const auto& a : ns.apis) {
            std::string pfx = ns.global ? ("declare function " + a.name) : ("  function " + a.name);
            bool found = dts.find(pfx + "(") != std::string::npos ||
                         dts.find(pfx + "<") != std::string::npos;
            ts.check("API " + ns.name + "." + a.name, found);
        }
        for (const auto& cb : ns.callbacks) {
            ts.check("Callback " + cb.name, dts.find("  " + cb.name + "?(") != std::string::npos);
        }
    }

#if defined(_WIN32)
    int tsc_rc = std::system("cmd /d /s /c \"tsc.cmd --version >NUL 2>NUL\"");
#else
    int tsc_rc = std::system("tsc --version >/dev/null 2>&1");
#endif
    if (tsc_rc == 0) {
        fs::path probe_ts = tmp_root / "dts_probe.ts";
        put_text(probe_ts,
            "function test_bindings() {\n"
            "  const id = entity_spawn();\n"
            "  node_set_name(id, \"box\");\n"
            "  const mr = node_add_component(id, \"render.MeshRenderer\");\n"
            "  if (!mr) return;\n"
            "  mr.geometry = 0;\n"
            "  mr.geometry = render.MeshGeometry.Sphere;\n"
            "  mr.geometry = \"Torus\";\n"
            "  const g: render.MeshGeometry = mr.geometry;\n"
            "  mr.geometry_size = vec3(1, 2, 3);\n"
            "  mr.geometry_size = [1, 2, 3];\n"
            "  mr.geometry_size = { x: 4 };\n"
            "  mr.geometry_size.y = 5;\n"
            "  mr.max_draw_distance = 32.0;\n"
            "  mr.occlusion_culled = true;\n"
            "  mr.occlusion_culled = 1;\n"
            "  const occ: boolean = mr.occlusion_culled;\n"
            "  const mat = node_add_component(id, \"asset.PbrMaterial\");\n"
            "  if (!mat) return;\n"
            "  mat.base_color = color(0.85, 0.35, 0.25);\n"
            "  mat.base_color = { r: 0.2, g: 0.4, b: 0.6 };\n"
            "  mat.base_color.r = 0.9;\n"
            "  mat.roughness = 0.68;\n"
            "  const tf = node_get_component(id, \"scene.Transform3D\");\n"
            "  if (tf) {\n"
            "    tf.local.position = vec3(1, 2, 3);\n"
            "    const wp: math.Vec3Data = node_local_to_world(id, tf.local.position);\n"
            "    const wp2: math.Vec3Data = node_local_to_world(id, 1, 2, 3);\n"
            "    void wp; void wp2;\n"
            "  }\n"
            "  const pf = node_add_component(id, \"render.ParticleField3D\");\n"
            "  if (pf) {\n"
            "    const cnt: number = pf.count;\n"
            "    // @ts-expect-error count is readonly\n"
            "    pf.count = 99;\n"
            "    void cnt;\n"
            "  }\n"
            "  const rb = node_add_component(id, \"physics.RigidBody3D\");\n"
            "  if (rb) {\n"
            "    const vx: number = rb.linear_velocity.x;\n"
            "    // @ts-expect-error linear_velocity is readonly nested struct\n"
            "    rb.linear_velocity.x = 5;\n"
            "    void vx;\n"
            "  }\n"
            "  // @ts-expect-error unknown property on MeshRenderer\n"
            "  mr.does_not_exist = 123;\n"
            "  void g; void occ;\n"
            "}\n"
            "void test_bindings;\n");
        std::string cmd1 =
#if defined(_WIN32)
            "cmd /d /s /c \"tsc.cmd --noEmit --strict --target ES2023 --lib ES2023 \"" +
            generated_path.string() + "\" \"" + probe_ts.string() + "\"\"";
#else
            "tsc --noEmit --strict --target ES2023 --lib ES2023 \"" +
            generated_path.string() + "\" \"" + probe_ts.string() + "\"";
#endif
        ts.check("tsc --strict 校验 maque.d.ts 与正/负向探针通过", std::system(cmd1.c_str()) == 0);
    }
}

// ---------------------------------------------------------------------------
// Suite 5: drift (native C++ codegen_drift — zero bash/MSYS2 dependency)
// Regenerates all files into a fresh temporary directory and performs a strict
// two-way file-set + byte-for-byte comparison against tracked generated/.
// ---------------------------------------------------------------------------

void run_drift_suite(TestState& ts, const fs::path& tmp_root, const fs::path& data_dir) {
    fs::path schema_dir = data_dir / "schema";
    fs::path tracked_dir = data_dir / "generated";
    fs::path out_dir = tmp_root / "drift_out";

    ThreadPool pool(0);
    auto r_tree = load_schema(schema_dir, 0, &pool);
    ts.check("drift: load schema", r_tree.has_value(), r_tree ? "" : r_tree.error());
    if (!r_tree) return;
    auto r_ns = parse_schema_tree(*r_tree);
    ts.check("drift: parse schema", r_ns.has_value(), r_ns ? "" : r_ns.error());
    if (!r_ns) return;
    auto r_reg = build_registry(*r_ns);
    ts.check("drift: build registry", r_reg.has_value());
    if (!r_reg) return;
    assign_type_ids(*r_ns);
    auto val = validate(*r_ns, *r_reg);
    auto imp = check_schema_imports(*r_tree, *r_ns);
    auto r_ifaces = parse_interfaces(*r_tree);
    ts.check("drift: schema validation clean",
             val.errors.empty() && imp.errors.empty() && r_ifaces.has_value());
    if (!r_ifaces) return;

    auto types = sorted_types(*r_ns);
    CodegenContext ctx{&(*r_tree), *r_ns, *r_ifaces, types};
    auto r_files = generate_all(ctx, 0, &pool);
    ts.check("drift: generate_all", r_files.has_value(), r_files ? "" : r_files.error());
    if (!r_files) return;

    auto r_w = write_generated_files(out_dir, *r_files, 0, &pool);
    ts.check("drift: write_generated_files", r_w.has_value() && r_w->written == r_files->size(),
             r_w ? "" : r_w.error());

    auto collect_rel_files = [](const fs::path& dir) {
        std::set<std::string> out;
        std::error_code ec;
        for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
            if (ec) break;
            if (entry.is_regular_file(ec)) {
                out.insert(entry.path().lexically_relative(dir).generic_string());
            }
        }
        return out;
    };

    auto tracked_set = collect_rel_files(tracked_dir);
    auto gen_set = collect_rel_files(out_dir);
    ts.check("drift: generated file set matches tracked generated/",
             tracked_set == gen_set,
             "tracked=" + std::to_string(tracked_set.size()) + " gen=" + std::to_string(gen_set.size()));

    std::vector<std::string> diff_files;
    for (const auto& rel : gen_set) {
        auto a = read_file_binary(tracked_dir / rel);
        auto b = read_file_binary(out_dir / rel);
        if (!a || !b || *a != *b) diff_files.push_back(rel);
    }
    ts.check("drift: all generated files match tracked generated/ byte-for-byte",
             diff_files.empty(), join_vec(diff_files, ", "));
}

} // namespace

int main(int argc, char** argv) {
    std::string suite = "all";
    fs::path data_dir;

#ifdef MAQUE_DATA_DIR_DEFAULT
    data_dir = MAQUE_DATA_DIR_DEFAULT;
#endif

    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--suite" && i + 1 < argc) {
            suite = argv[++i];
        } else if (a.starts_with("--suite=")) {
            suite = std::string(a.substr(8));
        } else if (a == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (a.starts_with("--data-dir=")) {
            data_dir = std::string(a.substr(11));
        }
    }

    if (data_dir.empty()) {
        std::error_code ec;
        if (fs::exists("modules/core/data/schema", ec)) data_dir = fs::absolute("modules/core/data", ec);
        else if (fs::exists("schema", ec)) data_dir = fs::current_path(ec);
    }

    fs::path tmp_root;
    std::string tmp_tag = "codegen-" + suite;
    if (!setup_tmp_root(tmp_tag.c_str(), tmp_root)) {
        std::print(stderr, "codegen_test: 无法创建临时目录\n");
        return 77;
    }

    TestState ts;
    if (suite == "all" || suite == "unit")           run_unit_suite(ts, tmp_root, data_dir);
    if (suite == "all" || suite == "schema_imports") run_schema_imports_suite(ts, tmp_root);
    if (suite == "all" || suite == "scn_schema")     run_scn_schema_suite(ts, data_dir);
    if (suite == "all" || suite == "dts_schema")     run_dts_schema_suite(ts, tmp_root, data_dir);
    if (suite == "all" || suite == "drift")          run_drift_suite(ts, tmp_root, data_dir);

    std::error_code rm_ec;
    fs::remove_all(tmp_root, rm_ec);

    if (!ts.fails.empty()) {
        for (const auto& f : ts.fails) std::print(stderr, "FAIL: {}\n", f);
        std::print(stderr, "\ncodegen_test[{}]: {} failed, {} passed\n", suite, ts.fails.size(), ts.pass);
        return 1;
    }
    std::print("codegen_test[{}]: {} check(s) passed\n", suite, ts.pass);
    return 0;
}
