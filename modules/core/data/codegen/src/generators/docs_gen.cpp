#include "maque/codegen/generators/docs_gen.hpp"

#include "maque/codegen/common.hpp"
#include "maque/codegen/writer.hpp"

#include <unordered_map>

namespace maque::codegen {

namespace {

std::string md_esc(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '|') out.append("\\|");
        else out.push_back(c);
    }
    return out;
}

std::string attrs_str(const YamlValue::Map& attrs) {
    if (attrs.empty()) return {};
    std::string out;
    for (size_t i = 0; i < attrs.size(); ++i) {
        if (i > 0) out.append(", ");
        const auto& [k, v] = attrs[i];
        if (v.is_bool() && v.as_bool()) {
            out.append(k);
        } else {
            out.append(k);
            out.append(": ");
            out.append(v.to_string_js());
        }
    }
    return out;
}

} // namespace

std::string gen_api_doc(const std::vector<NamespaceDef>& namespaces,
                        const std::vector<InterfaceDef>& interfaces) {
    size_t api_count = 0, ctrl_count = 0, cb_count = 0, mod_count = 0;
    for (const auto& ns : namespaces) {
        api_count += ns.apis.size();
        ctrl_count += ns.controls.size();
        cb_count += ns.callbacks.size();
        if (ns.module_abi.has_value()) ++mod_count;
    }

    StringBuilder sb(140000);
    sb.line("# maque API 参考（自动生成）");
    sb.line();
    sb.line("> ⚠️ 本文件由 `modules/core/data/parser.js` 从 `schema/`（**唯一真相**）生成，**请勿手工编辑**。");
    sb.line("> 重新生成：`cmake --build build --target maque_codegen`，再运行 `tools/gen_api_docs.sh` 同步到 `docs/api/`。");
    sb.line();
    sb.append("统计：脚本 API **"); sb.append_u64(api_count);
    sb.append("** 个 · 控制面方法 **"); sb.append_u64(ctrl_count);
    sb.append("** 个 · 事件回调 **"); sb.append_u64(cb_count);
    sb.append("** 个 · 模块 C ABI **"); sb.append_u64(mod_count);
    sb.append("** 个 · 插件接口 **"); sb.append_u64(interfaces.size());
    sb.line("** 个。");
    sb.line();
    sb.line("## 目录");
    sb.line();
    sb.line("1. [脚本 API（api_list）](#1-脚本-apiapilist)");
    sb.line("2. [控制面方法（control_list，AI/MCP）](#2-控制面方法control_listaimcp)");
    sb.line("3. [脚本事件回调（callbacks）](#3-脚本事件回调callbacks)");
    sb.line("4. [插件接口（interface → C vtable）](#4-插件接口interface--c-vtable)");
    sb.line("5. [模块 C ABI（module_abi）](#5-模块-c-abimodule_abi)");
    sb.line("6. [数据类型与组件](TYPES.md)");
    sb.line();

    // 1. Script APIs
    sb.line("## 1. 脚本 API（api_list）");
    sb.line();
    sb.line("脚本里直接调用（`host` 命名空间为全局函数，无前缀；其余为 `<ns>.<fn>`）。");
    sb.line("`ctx` = 首参注入引擎实例（脚本不可见）。");
    sb.line();
    for (const auto& ns : namespaces) {
        if (ns.apis.empty()) continue;
        sb.append("### "); sb.append(ns.name);
        if (ns.global) sb.append("（全局，无前缀）");
        if (!ns.source.empty()) { sb.append(" · `"); sb.append(ns.source); sb.push('`'); }
        sb.line();
        sb.line();
        sb.line("| 函数 | 参数 | 返回 | 说明 |");
        sb.line("|------|------|------|------|");
        for (const auto& a : ns.apis) {
            std::string name = ns.global ? a.name : (ns.name + "." + a.name);
            std::string args;
            for (size_t i = 0; i < a.args.size(); ++i) {
                if (i > 0) args.append(", ");
                args.append(a.args[i].name); args.append(": "); args.append(a.args[i].type);
            }
            std::vector<std::string> notes;
            if (a.manual.has_value() && !a.manual->empty()) notes.push_back("MANUAL → `" + *a.manual + "`");
            if (a.ctx) notes.push_back("ctx");
            if (a.doc.has_value() && !a.doc->empty()) notes.push_back(*a.doc);
            std::string note;
            for (size_t i = 0; i < notes.size(); ++i) {
                if (i > 0) note.append(" · ");
                note.append(notes[i]);
            }
            std::string args_esc = md_esc(args);
            sb.append("| `"); sb.append(name); sb.append("` | ");
            sb.append(args_esc.empty() ? std::string_view("—") : std::string_view(args_esc));
            sb.append(" | "); sb.append(md_esc(a.returns));
            sb.append(" | "); sb.append(note); sb.line(" |");
        }
        sb.line();
    }

    // 2. Control-plane methods
    sb.line("## 2. 控制面方法（control_list，AI/MCP）");
    sb.line();
    sb.line("JSON-RPC（`{\"jsonrpc\":\"2.0\",\"id\":N,\"method\":\"<方法>\",\"params\":{…}}`）；");
    sb.line("同一份声明还生成 MCP `tools/list`（含类型化 `inputSchema`）。");
    sb.line();
    sb.line("| 方法 | 参数 | MCP 类型 |");
    sb.line("|------|------|----------|");
    for (const auto& ns : namespaces) {
        for (const auto& c : ns.controls) {
            std::string args, types_s;
            for (size_t i = 0; i < c.args.size(); ++i) {
                if (i > 0) { args.append(", "); types_s.append(", "); }
                args.append(c.args[i].name); args.append(": "); args.append(c.args[i].type);
                types_s.append(json_type_for(c.args[i].type));
            }
            std::string args_esc = md_esc(args);
            sb.append("| `"); sb.append(c.method); sb.append("` | ");
            sb.append(args_esc.empty() ? std::string_view("—") : std::string_view(args_esc));
            sb.append(" | ");
            sb.append(types_s.empty() ? std::string_view("—") : std::string_view(types_s));
            sb.line(" |");
        }
    }
    sb.line();

    // 3. Callbacks
    sb.line("## 3. 脚本事件回调（callbacks）");
    sb.line();
    sb.line("引擎按名字调用脚本里的全局函数；`触发` 列为对应输入事件（无则非输入触发）。");
    sb.line();
    sb.line("| 回调 | 参数 | 触发 |");
    sb.line("|------|------|------|");
    for (const auto& ns : namespaces) {
        for (const auto& cb : ns.callbacks) {
            std::string args;
            for (size_t i = 0; i < cb.args.size(); ++i) {
                if (i > 0) args.append(", ");
                args.append(cb.args[i].name); args.append(": "); args.append(cb.args[i].type);
            }
            std::string args_esc = md_esc(args);
            std::string on_esc = cb.on.has_value() ? md_esc(*cb.on) : std::string();
            sb.append("| `"); sb.append(cb.name); sb.append("` | ");
            sb.append(args_esc.empty() ? std::string_view("—") : std::string_view(args_esc));
            sb.append(" | ");
            sb.append(on_esc.empty() ? std::string_view("—") : std::string_view(on_esc));
            sb.line(" |");
        }
    }
    sb.line();

    // 4. Plugin interfaces
    sb.line("## 4. 插件接口（interface → C vtable）");
    sb.line();
    sb.line("跨 `.so` 的唯一函数表；宿主经 `maque::module`(dlopen) 加载并校验版本/结构大小。");
    sb.line();
    for (const auto& it : interfaces) {
        sb.append("### "); sb.append(it.name); sb.append(" v"); sb.append_i64(it.version);
        sb.append(" — `"); sb.append(it.api_name); sb.line("`");
        sb.line();
        if (!it.records.empty()) {
            sb.line("记录（POD）：");
            sb.line();
            for (const auto& rec : it.records) {
                sb.append("- `"); sb.append(rec.name); sb.append("`：");
                for (size_t i = 0; i < rec.fields.size(); ++i) {
                    if (i > 0) sb.append(", ");
                    sb.append(rec.fields[i].name); sb.append(": "); sb.append(rec.fields[i].type);
                }
                sb.line();
            }
            sb.line();
        }
        sb.line("| 方法 | 参数 | 返回 |");
        sb.line("|------|------|------|");
        for (const auto& m : it.methods) {
            std::string args;
            for (size_t i = 0; i < m.args.size(); ++i) {
                if (i > 0) args.append(", ");
                args.append(m.args[i].name); args.append(": "); args.append(m.args[i].type);
            }
            std::string args_esc = md_esc(args);
            sb.append("| `"); sb.append(m.fn); sb.append("` | ");
            sb.append(args_esc.empty() ? std::string_view("—") : std::string_view(args_esc));
            sb.append(" | "); sb.append(md_esc(m.returns)); sb.line(" |");
        }
        sb.line();
    }

    // 5. Module C ABIs
    sb.line("## 5. 模块 C ABI（module_abi）");
    sb.line();
    sb.line("每模块的公开 C 头由 DSL 生成（原手写头是 `#include \"abi/<mod>.h\"` shim）；");
    sb.line("`language: cxx` 的模块生成命名空间声明。");
    sb.line();
    for (const auto& ns : namespaces) {
        if (!ns.module_abi.has_value()) continue;
        const auto& m = *ns.module_abi;
        sb.append("### "); sb.append(m.module); sb.append(" — `"); sb.append(m.abi_name);
        sb.append("` v"); sb.append_i64(m.version);
        if (m.language == "cxx") sb.append("（C++）");
        sb.line();
        sb.line();
        sb.append("头文件：`build/modules/core/data/generated/abi/"); sb.append(m.module);
        sb.append(".h` · 宏：`MQ_"); sb.append(to_upper_ascii(m.module));
        sb.line("_ABI_VERSION` / `_IFACE_NAME`");
        sb.line();
        if (m.summary.has_value() && !m.summary->empty()) {
            sb.line(*m.summary);
            sb.line();
        }
        if (!m.enums.empty()) {
            sb.line("枚举：");
            sb.line();
            for (const auto& e : m.enums) {
                sb.append("- ");
                if (e.name.has_value() && !e.name->empty()) {
                    sb.push('`'); sb.append(*e.name); sb.push('`');
                } else {
                    sb.append("(匿名)");
                }
                sb.append("：");
                for (size_t i = 0; i < e.values.size(); ++i) {
                    if (i > 0) sb.append(", ");
                    sb.append(e.values[i].name); sb.push('='); sb.append_i64(e.values[i].value);
                }
                sb.line();
            }
            sb.line();
        }
        if (!m.structs.empty()) {
            sb.line("结构体：");
            sb.line();
            for (const auto& st : m.structs) {
                sb.append("- `"); sb.append(st.name); sb.append("`：");
                for (size_t i = 0; i < st.fields.size(); ++i) {
                    if (i > 0) sb.append(", ");
                    sb.append(st.fields[i].name); sb.append(": "); sb.append(st.fields[i].type);
                }
                sb.line();
            }
            sb.line();
        }
        sb.line("| 函数 | 返回 | 参数 |");
        sb.line("|------|------|------|");
        for (const auto& f : m.fns) {
            std::string args;
            for (size_t i = 0; i < f.args.size(); ++i) {
                if (i > 0) args.append(", ");
                args.append(f.args[i].name); args.append(": "); args.append(f.args[i].type);
            }
            std::string args_esc = md_esc(args);
            sb.append("| `"); sb.append(f.name); sb.append("` | ");
            sb.append(md_esc(f.returns)); sb.append(" | ");
            sb.append(args_esc.empty() ? std::string_view("—") : std::string_view(args_esc));
            sb.line(" |");
        }
        sb.line();
    }

    sb.pop_trailing_newline(); // matches parser.js L.join('\n') where last element is ''
    return sb.take();
}

std::string gen_type_doc(const std::vector<const TypeDef*>& types) {
    StringBuilder sb(types.size() * 380 + 2048);
    sb.line("# maque 数据类型参考（自动生成）");
    sb.line();
    sb.line("> ⚠️ 由 `modules/core/data/parser.js` 从 `schema/` 生成，**请勿手工编辑**。");
    sb.line("> 这些类型同时生成 C++ 头（`maque_types.h`）与 C ABI 描述符（`maque_desc.*`）；`role` 表示引擎会通用处理该组件的语义。");
    sb.line();
    sb.append("共 **"); sb.append_u64(types.size());
    sb.line("** 个类型。字段格式：`名称: 类型 = 默认值 (attrs)`。");
    sb.line();

    // Group by namespace preserving first-seen order in `types` (matches JS Map insertion order).
    struct NsGroup {
        std::string_view ns;
        std::vector<const TypeDef*> list;
    };
    std::vector<NsGroup> groups;
    std::unordered_map<std::string_view, size_t> group_idx;
    for (const TypeDef* t : types) {
        auto [it, ins] = group_idx.emplace(t->ns, groups.size());
        if (ins) groups.push_back({t->ns, {t}});
        else groups[it->second].list.push_back(t);
    }

    for (const auto& g : groups) {
        sb.append("## "); sb.append(g.ns); sb.append("（"); sb.append_u64(g.list.size()); sb.append("）");
        if (!g.list.empty() && !g.list[0]->source.empty()) {
            sb.append(" · `"); sb.append(g.list[0]->source); sb.push('`');
        }
        sb.line();
        sb.line();
        for (const TypeDef* t : g.list) {
            if (t->kind == TypeDef::Kind::Enum) {
                sb.append("### "); sb.append(t->fq_name); sb.line(" — enum");
            } else if (t->kind == TypeDef::Kind::Alias) {
                sb.append("### "); sb.append(t->fq_name); sb.append(" — alias `");
                sb.append(t->alias_text); sb.line("`");
            } else {
                std::optional<uint32_t> sz = t->size.has_value() ? t->size : type_size(*t);
                sb.append("### "); sb.append(t->fq_name); sb.append(" — struct (");
                if (sz.has_value()) { sb.append_u32(*sz); sb.push('B'); }
                else { sb.append("变长（含动态成员）"); }
                sb.line(")");
            }
            sb.line();
            if (!t->roles.empty()) {
                sb.append("role: `");
                for (size_t i = 0; i < t->roles.size(); ++i) {
                    if (i > 0) sb.append(", ");
                    sb.append(t->roles[i]);
                }
                sb.line("`");
                sb.line();
            }
            if (t->kind == TypeDef::Kind::Enum) {
                sb.line("| 值 | 数值 |");
                sb.line("|----|------|");
                for (const auto& v : t->values) {
                    sb.append("| `"); sb.append(v.name); sb.append("` | ");
                    sb.append_i64(v.value); sb.line(" |");
                }
            } else if (t->kind == TypeDef::Kind::Struct) {
                if (t->fields.empty()) {
                    sb.line("（无字段）");
                } else {
                    sb.line("| 字段 | 类型 | 默认值 | attrs |");
                    sb.line("|------|------|--------|-------|");
                    for (const auto& f : t->fields) {
                        std::string def_s = "—";
                        if (f.default_value.has_value()) {
                            if (f.default_value->is_seq()) {
                                def_s = "{";
                                const auto& seq = f.default_value->as_seq();
                                for (size_t i = 0; i < seq.size(); ++i) {
                                    if (i > 0) def_s.append(", ");
                                    def_s.append(seq[i].to_string_js());
                                }
                                def_s.push_back('}');
                            } else {
                                def_s = f.default_value->to_string_js();
                            }
                        }
                        sb.append("| `"); sb.append(f.name); sb.append("` | ");
                        sb.append(md_esc(f.type_text)); sb.append(" | ");
                        sb.append(md_esc(def_s)); sb.append(" | ");
                        sb.append(md_esc(attrs_str(f.attrs))); sb.line(" |");
                    }
                }
            }
            sb.line();
        }
    }

    sb.pop_trailing_newline(); // matches parser.js L.join('\n') where last element is ''
    return sb.take();
}

} // namespace maque::codegen
