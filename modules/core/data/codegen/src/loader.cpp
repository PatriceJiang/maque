#include "maque/codegen/loader.hpp"

#include "maque/codegen/common.hpp"
#include "maque/codegen/thread_pool.hpp"
#include "maque/codegen/writer.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace maque::codegen {

namespace {

std::string fast_path_key(const std::filesystem::path& p) {
    std::string s = p.lexically_normal().generic_string();
#if defined(_WIN32)
    return to_lower_ascii(s);
#else
    return s;
#endif
}

bool is_yaml_filename(std::string_view name) noexcept {
    if (name.size() >= 5) {
        auto tail = to_lower_ascii(name.substr(name.size() - 5));
        if (tail == ".yaml") return true;
    }
    if (name.size() >= 4) {
        auto tail = to_lower_ascii(name.substr(name.size() - 4));
        if (tail == ".yml") return true;
    }
    return false;
}

std::string normalize_rel_path(const std::filesystem::path& root, const std::filesystem::path& target) {
    return target.lexically_relative(root).generic_string();
}

bool is_import_entry(const YamlValue& e) noexcept {
    return e.is_map() && (e.has("import") || e.has("imports"));
}

Result<std::vector<std::string>> import_paths_of(const YamlValue& entry, std::string_view rel) {
    std::vector<std::string> out;
    auto push_path = [&](const YamlValue& v) -> Status {
        if (!v.is_string() || trim_ascii(v.as_string()).empty()) {
            return make_err(std::string(rel) + ": import 路径必须是非空字符串");
        }
        out.emplace_back(trim_ascii(v.as_string()));
        return {};
    };
    if (const auto* single = entry.find("import")) {
        if (auto st = push_path(*single); !st) return make_err(st.error());
    }
    if (const auto* multi = entry.find("imports")) {
        if (!multi->is_seq()) {
            return make_err(std::string(rel) + ": imports 必须是路径数组");
        }
        for (const auto& item : multi->as_seq()) {
            if (auto st = push_path(item); !st) return make_err(st.error());
        }
    }
    return out;
}

struct PreloadedYaml {
    std::filesystem::path abs_path;
    std::string raw;
    YamlValue doc;
    std::string error_msg;
    bool ok = false;
};

Result<FieldDef> parse_field(std::string_view ns_name, std::string_view type_name, const YamlValue& f) {
    if (!f.is_map() || !f.has("name") || !f.has("type")) {
        return make_err("invalid field in " + std::string(ns_name) + "." + std::string(type_name) +
                        " (needs name + type)");
    }
    const auto* name_v = f.find("name");
    const auto* type_v = f.find("type");
    std::string type_text = type_v->to_string_js();
    auto parsed_type = parse_type_expr(type_text);
    if (!parsed_type) return make_err(parsed_type.error());

    FieldDef out;
    out.name = name_v->to_string_js();
    out.type_text = std::move(type_text);
    out.type_node = std::move(*parsed_type);

    if (const auto* def_v = f.find("default"); def_v && !def_v->is_null()) {
        out.default_value = *def_v;
    }
    if (const auto* doc_v = f.find("doc"); doc_v && !doc_v->is_null()) {
        out.doc = doc_v->to_string_js();
    }
    if (const auto* attrs_v = f.find("attrs"); attrs_v && attrs_v->is_map()) {
        out.attrs = attrs_v->as_map();
    }
    return out;
}

Result<std::unique_ptr<TypeDef>> parse_type_def(std::string_view ns_name, const YamlValue& def) {
    if (!def.is_map()) {
        return make_err("invalid type definition in namespace \"" + std::string(ns_name) + "\"");
    }

    const auto* struct_v = def.find("struct");
    const auto* class_v = def.find("class");
    if (struct_v != nullptr || class_v != nullptr) {
        auto t = std::make_unique<TypeDef>();
        t->kind = TypeDef::Kind::Struct;
        t->ns = std::string(ns_name);
        t->name = (struct_v != nullptr ? struct_v : class_v)->to_string_js();
        t->fq_name = t->ns + "." + t->name;
        if (const auto* sz = def.find("size"); sz && !sz->is_null()) {
            auto v = sz->to_int64_js();
            if (!v) return make_err(v.error());
            t->size = static_cast<uint32_t>(*v);
        }
        if (const auto* al = def.find("align"); al && !al->is_null()) {
            auto v = al->to_int64_js();
            if (!v) return make_err(v.error());
            t->align = static_cast<uint32_t>(*v);
        }
        if (const auto* fields_v = def.find("fields"); fields_v && fields_v->is_seq()) {
            t->fields.reserve(fields_v->as_seq().size());
            for (const auto& f : fields_v->as_seq()) {
                auto pf = parse_field(ns_name, t->name, f);
                if (!pf) return make_err(pf.error());
                t->fields.push_back(std::move(*pf));
            }
        }
        if (const auto* roles_v = def.find("roles"); roles_v && roles_v->is_seq()) {
            t->roles.reserve(roles_v->as_seq().size());
            for (const auto& r : roles_v->as_seq()) {
                t->roles.push_back(r.to_string_js());
            }
        }
        return t;
    }

    if (const auto* enum_v = def.find("enum")) {
        auto t = std::make_unique<TypeDef>();
        t->kind = TypeDef::Kind::Enum;
        t->ns = std::string(ns_name);
        t->name = enum_v->to_string_js();
        t->fq_name = t->ns + "." + t->name;
        if (const auto* u = def.find("underlying"); u && !u->is_null()) {
            t->underlying = u->to_string_js();
        } else {
            t->underlying = "int32_t";
        }
        if (const auto* vals = def.find("values"); vals && vals->is_seq()) {
            t->values.reserve(vals->as_seq().size());
            for (const auto& v : vals->as_seq()) {
                EnumValueDef ev;
                if (const auto* vn = v.find("name")) ev.name = vn->to_string_js();
                if (const auto* vv = v.find("value"); vv && !vv->is_null()) {
                    auto iv = vv->to_int64_js();
                    if (!iv) return make_err(iv.error());
                    ev.raw_value = *iv;
                }
                t->values.push_back(std::move(ev));
            }
        }
        return t;
    }

    if (const auto* alias_v = def.find("alias")) {
        std::string name;
        std::string target_text;
        if (alias_v->is_string()) {
            std::string_view sv = trim_ascii(alias_v->as_string());
            size_t eq = sv.find('=');
            if (eq == std::string_view::npos) {
                return make_err("invalid alias \"" + alias_v->as_string() + "\" in namespace \"" +
                                std::string(ns_name) + "\"");
            }
            std::string_view lhs = trim_ascii(sv.substr(0, eq));
            std::string_view rhs = trim_ascii(sv.substr(eq + 1));
            if (!is_valid_ident(lhs) || rhs.empty()) {
                return make_err("invalid alias \"" + alias_v->as_string() + "\" in namespace \"" +
                                std::string(ns_name) + "\"");
            }
            name = std::string(lhs);
            target_text = std::string(rhs);
        } else if (alias_v->is_map()) {
            const auto* n = alias_v->find("name");
            const auto* tgt = alias_v->find("target");
            name = n ? n->to_string_js() : "undefined";
            target_text = tgt ? tgt->to_string_js() : "undefined";
        } else {
            return make_err("invalid alias definition in namespace \"" + std::string(ns_name) + "\"");
        }
        auto parsed = parse_type_expr(target_text);
        if (!parsed) return make_err(parsed.error());
        auto t = std::make_unique<TypeDef>();
        t->kind = TypeDef::Kind::Alias;
        t->ns = std::string(ns_name);
        t->name = std::move(name);
        t->fq_name = t->ns + "." + t->name;
        t->alias_text = std::move(target_text);
        t->alias_node = std::make_unique<TypeNode>(std::move(*parsed));
        return t;
    }

    return make_err("type definition in namespace \"" + std::string(ns_name) +
                    "\" has no struct/class/enum/alias key");
}

Result<ApiDef> parse_api_def(std::string_view ns_name, const YamlValue& def) {
    if (!def.is_map() || !def.has("fn")) {
        return make_err("invalid api definition in namespace \"" + std::string(ns_name) + "\"");
    }
    const std::string fn_name = def.find("fn")->to_string_js();

    std::vector<ApiArgDef> args;
    if (const auto* args_v = def.find("args"); args_v && args_v->is_seq()) {
        args.reserve(args_v->as_seq().size());
        for (const auto& a : args_v->as_seq()) {
            ApiArgDef arg;
            const auto* an = a.find("name");
            const auto* at = a.find("type");
            arg.name = an ? an->to_string_js() : "undefined";
            arg.type = at ? at->to_string_js() : "undefined";
            if (const auto* opt = a.find("optional"); opt && opt->is_bool())
                arg.optional = opt->to_bool_js();
            args.push_back(std::move(arg));
        }
    }
    if (args.size() > 16) {
        return make_err("api \"" + std::string(ns_name) + "." + fn_name + "\" has " +
                        std::to_string(args.size()) + " args; script ABI limit is 16");
    }
    std::unordered_set<std::string_view> names;
    names.reserve(args.size() * 2 + 1);
    for (const auto& arg : args) {
        if (!is_valid_ident(arg.name) || !names.insert(arg.name).second) {
            return make_err("invalid or duplicate api arg \"" + arg.name + "\" in \"" +
                            std::string(ns_name) + "." + fn_name + "\"");
        }
        if (!is_api_scalar(arg.type) && arg.type != "string" && arg.type != "bytes" &&
            !is_single_dot_ident(arg.type)) {
            return make_err("unsupported api arg type \"" + arg.type + "\" in \"" +
                            std::string(ns_name) + "." + fn_name + "\"");
        }
    }

    std::string returns = "void";
    if (const auto* ret_v = def.find("returns"); ret_v && !ret_v->is_null()) {
        returns = ret_v->to_string_js();
    }
    if (returns != "void" && returns != "string" && returns != "bytes" && returns != "component" &&
        !is_api_scalar(returns) && !is_single_dot_ident(returns)) {
        return make_err("unsupported api return type \"" + returns + "\" in \"" +
                        std::string(ns_name) + "." + fn_name + "\"");
    }

    bool any_bytes_arg = std::any_of(args.begin(), args.end(),
                                     [](const ApiArgDef& a) { return a.type == "bytes"; });
    if (returns == "bytes" || any_bytes_arg) {
        bool valid_bytes = (returns == "bytes") &&
            std::all_of(args.begin(), args.end(), [](const ApiArgDef& a) {
                return a.type == "bytes" || is_api_scalar(a.type);
            });
        if (!valid_bytes) {
            return make_err("api \"" + std::string(ns_name) + "." + fn_name +
                            "\": bytes bindings require a bytes return and only bytes/numeric args");
        }
    }

    ApiDef out;
    out.ns = std::string(ns_name);
    out.name = fn_name;
    out.args = std::move(args);
    out.returns = std::move(returns);
    if (const auto* man_v = def.find("manual"); man_v && !man_v->is_null()) {
        out.manual = man_v->to_string_js();
    }
    if (const auto* ctx_v = def.find("ctx")) {
        out.ctx = ctx_v->to_bool_js();
    }
    if (const auto* doc_v = def.find("doc"); doc_v && !doc_v->is_null()) {
        out.doc = doc_v->to_string_js();
    }
    return out;
}

Result<ModuleAbiDef> parse_module_abi(std::string_view ns_name, const YamlValue& ma) {
    const auto* mod_v = ma.find("module");
    if (!mod_v || !mod_v->to_bool_js()) {
        return make_err("module_abi in \"" + std::string(ns_name) + "\" needs a module name");
    }
    ModuleAbiDef out;
    out.module = mod_v->to_string_js();
    if (const auto* ver_v = ma.find("version"); ver_v && !ver_v->is_null()) {
        auto iv = ver_v->to_int64_js();
        if (!iv) return make_err(iv.error());
        out.version = static_cast<int>(*iv);
    }
    if (const auto* lang_v = ma.find("language"); lang_v && !lang_v->is_null()) {
        out.language = lang_v->to_string_js();
    }
    if (const auto* ns_v = ma.find("namespace"); ns_v && !ns_v->is_null()) {
        out.name_space = ns_v->to_string_js();
    }
    if (const auto* abi_v = ma.find("abi_name"); abi_v && !abi_v->is_null()) {
        out.abi_name = abi_v->to_string_js();
    } else {
        out.abi_name = "maque." + out.module;
    }
    if (const auto* sum_v = ma.find("summary"); sum_v && !sum_v->is_null()) {
        out.summary = sum_v->to_string_js();
    }
    if (const auto* inc_v = ma.find("includes"); inc_v && inc_v->is_seq()) {
        for (const auto& s : inc_v->as_seq()) out.includes.push_back(s.to_string_js());
    }
    if (const auto* op_v = ma.find("opaque"); op_v && op_v->is_seq()) {
        for (const auto& s : op_v->as_seq()) out.opaque.push_back(s.to_string_js());
    }
    if (const auto* enums_v = ma.find("enums"); enums_v && enums_v->is_seq()) {
        for (const auto& e : enums_v->as_seq()) {
            ModuleAbiEnum me;
            if (const auto* en = e.find("name"); en && !en->is_null()) me.name = en->to_string_js();
            if (const auto* ed = e.find("doc"); ed && !ed->is_null()) me.doc = ed->to_string_js();
            if (const auto* vals = e.find("values"); vals && vals->is_seq()) {
                for (const auto& v : vals->as_seq()) {
                    ModuleAbiEnumVal mv;
                    if (const auto* vn = v.find("name")) mv.name = vn->to_string_js();
                    if (const auto* vv = v.find("value")) {
                        auto iv = vv->to_int64_js();
                        if (!iv) return make_err(iv.error());
                        mv.value = *iv;
                    }
                    if (const auto* vd = v.find("doc"); vd && !vd->is_null()) mv.doc = vd->to_string_js();
                    me.values.push_back(std::move(mv));
                }
            }
            out.enums.push_back(std::move(me));
        }
    }
    if (const auto* structs_v = ma.find("structs"); structs_v && structs_v->is_seq()) {
        for (const auto& st : structs_v->as_seq()) {
            ModuleAbiStruct ms;
            if (const auto* sn = st.find("name")) ms.name = sn->to_string_js();
            if (const auto* sd = st.find("doc"); sd && !sd->is_null()) ms.doc = sd->to_string_js();
            if (const auto* flds = st.find("fields"); flds && flds->is_seq()) {
                for (const auto& f : flds->as_seq()) {
                    ModuleAbiField mf;
                    if (const auto* fn = f.find("name")) mf.name = fn->to_string_js();
                    if (const auto* ft = f.find("type")) mf.type = ft->to_string_js();
                    if (const auto* fd = f.find("doc"); fd && !fd->is_null()) mf.doc = fd->to_string_js();
                    ms.fields.push_back(std::move(mf));
                }
            }
            out.structs.push_back(std::move(ms));
        }
    }
    if (const auto* code_v = ma.find("code"); code_v && !code_v->is_null()) {
        out.code = code_v->to_string_js();
    }
    if (const auto* consts_v = ma.find("consts"); consts_v && consts_v->is_seq()) {
        for (const auto& c : consts_v->as_seq()) {
            ModuleAbiConst mc;
            if (const auto* cn = c.find("name")) mc.name = cn->to_string_js();
            if (const auto* ct = c.find("type")) mc.type = ct->to_string_js();
            if (const auto* cv = c.find("value")) mc.value = cv->to_string_js();
            if (const auto* cd = c.find("doc"); cd && !cd->is_null()) mc.doc = cd->to_string_js();
            out.consts.push_back(std::move(mc));
        }
    }
    if (const auto* td_v = ma.find("typedefs"); td_v && td_v->is_seq()) {
        for (const auto& td : td_v->as_seq()) {
            ModuleAbiTypedef mt;
            if (const auto* tn = td.find("name")) mt.name = tn->to_string_js();
            if (const auto* tt = td.find("type")) mt.type = tt->to_string_js();
            out.typedefs.push_back(std::move(mt));
        }
    }
    if (const auto* mc_v = ma.find("macros"); mc_v && mc_v->is_seq()) {
        for (const auto& m : mc_v->as_seq()) {
            ModuleAbiMacro mm;
            if (const auto* mn = m.find("name")) mm.name = mn->to_string_js();
            if (const auto* mv = m.find("value")) mm.value = mv->to_string_js();
            if (const auto* mvc = m.find("value_cxx"); mvc && !mvc->is_null()) mm.value_cxx = mvc->to_string_js();
            if (const auto* mr = m.find("raw"); mr && !mr->is_null()) mm.raw = mr->to_string_js();
            if (const auto* md = m.find("doc"); md && !md->is_null()) mm.doc = md->to_string_js();
            out.macros.push_back(std::move(mm));
        }
    }
    if (const auto* fns_v = ma.find("fns"); fns_v && fns_v->is_seq()) {
        for (const auto& f : fns_v->as_seq()) {
            ModuleAbiFn mf;
            if (const auto* fn = f.find("fn")) mf.name = fn->to_string_js();
            if (const auto* fr = f.find("returns"); fr && !fr->is_null()) mf.returns = fr->to_string_js();
            else mf.returns = "void";
            if (const auto* fd = f.find("doc"); fd && !fd->is_null()) mf.doc = fd->to_string_js();
            if (const auto* fa = f.find("args"); fa && fa->is_seq()) {
                for (const auto& a : fa->as_seq()) {
                    ModuleAbiField af;
                    if (const auto* an = a.find("name")) af.name = an->to_string_js();
                    if (const auto* at = a.find("type")) af.type = at->to_string_js();
                    if (const auto* ad = a.find("doc"); ad && !ad->is_null()) af.doc = ad->to_string_js();
                    mf.args.push_back(std::move(af));
                }
            }
            out.fns.push_back(std::move(mf));
        }
    }
    if (out.fns.empty()) {
        return make_err("module_abi \"" + out.module + "\" has no fns");
    }
    return out;
}

Result<NamespaceDef> parse_single_namespace_entry(const YamlValue& ns_entry) {
    const std::string ns_name = ns_entry.find("namespace")->to_string_js();

    const YamlValue* list_v = ns_entry.find("class_list");
    if (!list_v || list_v->is_null()) list_v = ns_entry.find("type_list");

    NamespaceDef ns;
    ns.name = ns_name;
    if (const auto* ver_v = ns_entry.find("version"); ver_v && !ver_v->is_null()) {
        auto iv = ver_v->to_int64_js();
        if (!iv) return make_err(iv.error());
        ns.version = static_cast<int>(*iv);
    }
    if (const auto* g_v = ns_entry.find("global")) {
        ns.global = g_v->to_bool_js();
    }

    if (list_v && !list_v->is_null()) {
        if (!list_v->is_seq()) {
            return make_err("namespace \"" + ns_name + "\" type list must be an array");
        }
        ns.types.reserve(list_v->as_seq().size());
        for (const auto& def : list_v->as_seq()) {
            auto pt = parse_type_def(ns_name, def);
            if (!pt) return make_err(pt.error());
            ns.types.push_back(std::move(*pt));
        }
    }

    if (const auto* api_v = ns_entry.find("api_list"); api_v && api_v->is_seq()) {
        ns.apis.reserve(api_v->as_seq().size());
        for (const auto& a : api_v->as_seq()) {
            auto pa = parse_api_def(ns_name, a);
            if (!pa) return make_err(pa.error());
            ns.apis.push_back(std::move(*pa));
        }
    }

    std::unordered_set<std::string> mutating_set;
    if (const auto* mut_v = ns_entry.find("control_mutating"); mut_v && mut_v->is_seq()) {
        for (const auto& m : mut_v->as_seq()) mutating_set.insert(m.to_string_js());
    }
    if (const auto* ctrl_v = ns_entry.find("control_list"); ctrl_v && ctrl_v->is_seq()) {
        ns.controls.reserve(ctrl_v->as_seq().size());
        for (const auto& c : ctrl_v->as_seq()) {
            if (!c.is_map() || !c.has("method")) {
                return make_err("invalid control definition in namespace \"" + ns_name + "\"");
            }
            ControlDef cd;
            cd.ns = ns_name;
            cd.method = c.find("method")->to_string_js();
            if (const auto* ca = c.find("args"); ca && ca->is_seq()) {
                for (const auto& a : ca->as_seq()) {
                    ControlArgDef arg;
                    if (const auto* an = a.find("name")) arg.name = an->to_string_js();
                    if (const auto* at = a.find("type")) arg.type = at->to_string_js();
                    cd.args.push_back(std::move(arg));
                }
            }
            if (const auto* s = c.find("summary"); s && !s->is_null()) {
                cd.summary = s->to_string_js();
            }
            bool explicit_mut = false;
            if (const auto* mv = c.find("mutating")) {
                explicit_mut = mv->is_bool() && mv->as_bool();
            }
            cd.mutating = explicit_mut || mutating_set.contains(cd.method);
            ns.controls.push_back(std::move(cd));
        }
    }

    if (const auto* ma_v = ns_entry.find("module_abi"); ma_v && ma_v->is_map()) {
        auto pm = parse_module_abi(ns_name, *ma_v);
        if (!pm) return make_err(pm.error());
        ns.module_abi = std::move(*pm);
    }

    if (const auto* cb_v = ns_entry.find("callbacks"); cb_v && cb_v->is_seq()) {
        ns.callbacks.reserve(cb_v->as_seq().size());
        for (const auto& cb : cb_v->as_seq()) {
            if (!cb.is_map() || !cb.has("name")) {
                return make_err("invalid callback definition in namespace \"" + ns_name + "\"");
            }
            CallbackDef cd;
            cd.ns = ns_name;
            cd.name = cb.find("name")->to_string_js();
            if (const auto* on_v = cb.find("on"); on_v && !on_v->is_null()) {
                cd.on = on_v->to_string_js();
            }
            if (const auto* ca = cb.find("args"); ca && ca->is_seq()) {
                for (const auto& a : ca->as_seq()) {
                    CallbackArgDef arg;
                    if (const auto* an = a.find("name")) arg.name = an->to_string_js();
                    if (const auto* at = a.find("type")) arg.type = at->to_string_js();
                    cd.args.push_back(std::move(arg));
                }
            }
            ns.callbacks.push_back(std::move(cd));
        }
    }

    return ns;
}

} // namespace

std::vector<std::filesystem::path> scan_schema_files(const std::filesystem::path& root_dir) {
    namespace fs = std::filesystem;
    std::error_code base_ec;
    fs::path abs_root = fs::absolute(root_dir, base_ec).lexically_normal();
    std::vector<fs::path> out;
    out.reserve(48);
    auto walk = [&](auto& self, const fs::path& dir) -> void {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            auto fname = entry.path().filename().string();
            if (fname.empty() || fname[0] == '.') continue;
            if (entry.is_directory(ec)) {
                if (fname != "generated" && fname != "node_modules") {
                    self(self, entry.path());
                }
            } else if (is_yaml_filename(fname)) {
                out.push_back(entry.path().lexically_normal());
            }
        }
    };
    walk(walk, abs_root);
    std::sort(out.begin(), out.end(), [](const fs::path& a, const fs::path& b) {
        return a.generic_string() < b.generic_string();
    });
    return out;
}

Result<SchemaTree> load_schema(const std::filesystem::path& schema_arg, unsigned jobs, ThreadPool* pool) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path abs = fs::absolute(schema_arg, ec).lexically_normal();
    if (!fs::exists(abs, ec) || ec) {
        return make_err("schema 不存在: " + abs.string());
    }
    const bool dir_mode = fs::is_directory(abs, ec);
    const fs::path entry_path = dir_mode ? (abs / std::string(kSchemaEntryName)) : abs;
    if (dir_mode && !fs::exists(entry_path, ec)) {
        return make_err("schema 目录缺少入口文件 " + std::string(kSchemaEntryName) + ": " + abs.string());
    }
    const fs::path root_dir = entry_path.parent_path();

    // Parallel pre-read & YAML parse in directory mode (errors deferred until a file is actually visited).
    std::unordered_map<std::string, PreloadedYaml> preloaded;
    std::vector<std::string> dir_files_rel;
    if (dir_mode) {
        auto all_files = scan_schema_files(root_dir);
        dir_files_rel.reserve(all_files.size());
        for (const auto& f : all_files) {
            dir_files_rel.push_back(normalize_rel_path(root_dir, f));
        }

        std::vector<PreloadedYaml> results(all_files.size());
        auto parse_one = [&](size_t idx) {
            auto& r = results[idx];
            r.abs_path = all_files[idx];
            auto raw = read_file_binary(all_files[idx]);
            if (!raw) {
                r.error_msg = std::move(raw.error());
                r.ok = false;
                return;
            }
            r.raw = std::move(*raw);
            auto doc = parse_yaml_document(r.raw);
            if (!doc) {
                r.error_msg = std::move(doc.error());
                r.ok = false;
                return;
            }
            r.doc = std::move(*doc);
            r.ok = true;
        };

        if (pool != nullptr) {
            pool->parallel_for(all_files.size(), parse_one);
        } else if (resolve_jobs(jobs) > 1 && all_files.size() > 2) {
            ThreadPool local_pool(jobs);
            local_pool.parallel_for(all_files.size(), parse_one);
        } else {
            for (size_t i = 0; i < all_files.size(); ++i) parse_one(i);
        }
        preloaded.reserve(results.size() * 2 + 1);
        for (auto& r : results) {
            std::string key = fast_path_key(r.abs_path);
            preloaded.emplace(std::move(key), std::move(r));
        }
    }

    SchemaTree tree;
    tree.entry_path = entry_path;
    tree.root_dir = root_dir;
    tree.dir_mode = dir_mode;
    tree.dir_files_rel = std::move(dir_files_rel);

    std::unordered_map<std::string, std::string> visited_rel;
    std::vector<std::string> stack_keys;
    std::vector<std::string> stack_rels;

    auto visit = [&](auto& self, const fs::path& file) -> Result<std::string> {
        fs::path normalized = file.is_absolute()
            ? file.lexically_normal()
            : fs::absolute(file).lexically_normal();
        std::string key = fast_path_key(normalized);
        std::string rel = normalize_rel_path(root_dir, normalized);

        for (size_t i = 0; i < stack_keys.size(); ++i) {
            if (stack_keys[i] == key) {
                std::string chain;
                for (size_t k = i; k < stack_rels.size(); ++k) {
                    if (k > i) chain.append(" → ");
                    chain.append(stack_rels[k]);
                }
                chain.append(" → ");
                chain.append(rel);
                return make_err("import 成环: " + chain);
            }
        }
        if (auto it = visited_rel.find(key); it != visited_rel.end()) {
            return it->second;
        }
        std::error_code fec;
        if (!fs::exists(normalized, fec) || fec) {
            return make_err("import 的文件不存在: " + rel);
        }
        if (fs::is_directory(normalized, fec)) {
            return make_err("import 目标是目录（应为文件）: " + rel);
        }

        std::string raw;
        YamlValue doc;
        auto pit = preloaded.find(key);
        if (pit != preloaded.end()) {
            if (!pit->second.ok) {
                return make_err(rel + ": YAML 解析失败: " + pit->second.error_msg);
            }
            raw = std::move(pit->second.raw);
            doc = std::move(pit->second.doc);
        } else {
            auto r_raw = read_file_binary(normalized);
            if (!r_raw) return make_err(r_raw.error());
            raw = std::move(*r_raw);
            auto r_doc = parse_yaml_document(raw);
            if (!r_doc) {
                return make_err(rel + ": YAML 解析失败: " + r_doc.error());
            }
            doc = std::move(*r_doc);
        }

        if (doc.is_null()) {
            doc = YamlValue::make_seq();
        }
        if (!doc.is_seq()) {
            return make_err(rel + ": 顶层必须是条目数组（namespace / interface / import）");
        }

        visited_rel.emplace(key, rel);
        stack_keys.push_back(key);
        stack_rels.push_back(rel);

        SchemaFileRecord rec;
        rec.abs_path = normalized;
        rec.rel = rel;
        rec.raw = std::move(raw);

        for (const auto& e : doc.as_seq()) {
            if (!is_import_entry(e)) continue;
            auto imps = import_paths_of(e, rel);
            if (!imps) return make_err(imps.error());
            for (const auto& imp : *imps) {
                fs::path target = (normalized.parent_path() / imp).lexically_normal();
                fs::path outside = target.lexically_relative(root_dir);
                std::string outside_str = outside.generic_string();
                if (outside_str.empty() || outside_str == ".." ||
                    outside_str.starts_with("../") || outside.is_absolute()) {
                    return make_err(rel + ": import \"" + imp + "\" 越出 schema 根目录");
                }
                auto dep_rel = self(self, target);
                if (!dep_rel) return make_err(dep_rel.error());
                rec.import_rels.push_back(std::move(*dep_rel));
            }
        }

        for (auto& e : doc.as_seq()) {
            if (is_import_entry(e)) continue;
            if (!e.is_map()) {
                return make_err(rel + ": 顶层条目必须是 namespace / interface / import 映射");
            }
            rec.entries.push_back(std::move(e));
        }

        stack_keys.pop_back();
        stack_rels.pop_back();
        tree.files.push_back(std::move(rec));
        return rel;
    };

    auto r = visit(visit, entry_path);
    if (!r) return make_err(r.error());
    return tree;
}

Result<std::vector<NamespaceDef>> parse_schema_document(const YamlValue& root) {
    if (!root.is_seq()) {
        return make_err("schema root must be an array of namespaces");
    }

    std::vector<NamespaceDef> namespaces;
    std::unordered_set<std::string> seen;

    for (const auto& entry : root.as_seq()) {
        if (!entry.is_map()) {
            return make_err("each namespace entry needs a \"namespace\" key");
        }
        if (entry.has("interface")) continue;
        if (!entry.has("namespace")) {
            return make_err("each namespace entry needs a \"namespace\" key");
        }
        std::string ns_name = entry.find("namespace")->to_string_js();
        if (!seen.insert(ns_name).second) {
            return make_err("duplicate namespace \"" + ns_name + "\"");
        }
        auto ns = parse_single_namespace_entry(entry);
        if (!ns) return make_err(ns.error());
        namespaces.push_back(std::move(*ns));
    }
    return namespaces;
}

Result<std::vector<NamespaceDef>> parse_schema_tree(const SchemaTree& tree) {
    std::vector<NamespaceDef> namespaces;
    std::unordered_map<std::string, size_t> by_name;

    for (const auto& file : tree.files) {
        std::unordered_set<std::string> seen_in_file;
        for (const auto& entry : file.entries) {
            if (!entry.is_map()) {
                return make_err("each namespace entry needs a \"namespace\" key");
            }
            if (entry.has("interface")) continue;
            if (!entry.has("namespace")) {
                return make_err("each namespace entry needs a \"namespace\" key");
            }
            std::string ns_name = entry.find("namespace")->to_string_js();
            if (!seen_in_file.insert(ns_name).second) {
                return make_err(file.rel + ": namespace \"" + ns_name + "\" 在同一文件内重复声明");
            }

            auto parsed = parse_single_namespace_entry(entry);
            if (!parsed) return make_err(parsed.error());
            NamespaceDef ns = std::move(*parsed);
            ns.source = file.rel;
            for (auto& t : ns.types) {
                if (t->source.empty()) t->source = file.rel;
            }

            auto it = by_name.find(ns.name);
            if (it == by_name.end()) {
                by_name.emplace(ns.name, namespaces.size());
                namespaces.push_back(std::move(ns));
                continue;
            }

            NamespaceDef& prev = namespaces[it->second];
            if (prev.version != ns.version) {
                return make_err("namespace \"" + ns.name + "\" 版本不一致: " + prev.source +
                                " v" + std::to_string(prev.version) + " vs " + file.rel +
                                " v" + std::to_string(ns.version));
            }
            if (prev.global != ns.global) {
                return make_err("namespace \"" + ns.name + "\": global 只能声明一次 (" +
                                prev.source + " / " + file.rel + ")");
            }
            if (prev.module_abi.has_value() && ns.module_abi.has_value()) {
                return make_err("namespace \"" + ns.name + "\": module_abi 只能声明一次 (" +
                                prev.source + " / " + file.rel + ")");
            }
            if (ns.module_abi.has_value()) {
                prev.module_abi = std::move(ns.module_abi);
            }
            for (auto& t : ns.types) prev.types.push_back(std::move(t));
            for (auto& a : ns.apis) prev.apis.push_back(std::move(a));
            for (auto& c : ns.controls) prev.controls.push_back(std::move(c));
            for (auto& cb : ns.callbacks) prev.callbacks.push_back(std::move(cb));
        }
    }

    return namespaces;
}

Result<std::vector<InterfaceDef>> parse_interfaces_from_entries(const std::vector<YamlValue>& entries) {
    std::vector<InterfaceDef> out;
    for (const auto& e : entries) {
        if (!e.is_map() || !e.has("interface")) continue;
        InterfaceDef iface;
        iface.name = e.find("interface")->to_string_js();
        if (const auto* abi = e.find("abi_name"); abi && !abi->is_null() && abi->to_bool_js()) {
            iface.api_name = abi->to_string_js();
        } else {
            iface.api_name = "maque." + iface.name;
        }
        if (const auto* ver = e.find("version"); ver && !ver->is_null() && ver->to_bool_js()) {
            auto iv = ver->to_int64_js();
            if (!iv) return make_err(iv.error());
            iface.version = static_cast<int>(*iv);
        } else {
            iface.version = 1;
        }
        if (const auto* recs = e.find("records"); recs && recs->is_seq()) {
            for (const auto& r : recs->as_seq()) {
                InterfaceRecordDef rd;
                if (const auto* rn = r.find("record")) rd.name = rn->to_string_js();
                if (const auto* rf = r.find("fields"); rf && rf->is_seq()) {
                    for (const auto& f : rf->as_seq()) {
                        InterfaceFieldDef fd;
                        if (const auto* fn = f.find("name")) fd.name = fn->to_string_js();
                        if (const auto* ft = f.find("type")) fd.type = ft->to_string_js();
                        rd.fields.push_back(std::move(fd));
                    }
                }
                iface.records.push_back(std::move(rd));
            }
        }
        if (const auto* meths = e.find("methods"); meths && meths->is_seq()) {
            for (const auto& m : meths->as_seq()) {
                InterfaceMethodDef md;
                if (const auto* mn = m.find("fn")) md.fn = mn->to_string_js();
                if (const auto* mr = m.find("returns"); mr && !mr->is_null()) md.returns = mr->to_string_js();
                else md.returns = "void";
                if (const auto* ma = m.find("args"); ma && ma->is_seq()) {
                    for (const auto& a : ma->as_seq()) {
                        InterfaceFieldDef fd;
                        if (const auto* an = a.find("name")) fd.name = an->to_string_js();
                        if (const auto* at = a.find("type")) fd.type = at->to_string_js();
                        md.args.push_back(std::move(fd));
                    }
                }
                iface.methods.push_back(std::move(md));
            }
        }
        out.push_back(std::move(iface));
    }
    return out;
}

Result<std::vector<InterfaceDef>> parse_interfaces(const SchemaTree& tree) {
    std::vector<InterfaceDef> out;
    for (const auto& file : tree.files) {
        auto part = parse_interfaces_from_entries(file.entries);
        if (!part) return make_err(part.error());
        for (auto& it : *part) out.push_back(std::move(it));
    }
    return out;
}

std::vector<std::string> schema_file_summary(const SchemaTree& tree,
                                             const std::vector<NamespaceDef>& namespaces) {
    std::unordered_map<std::string_view, std::vector<std::string_view>> ns_of_file;
    for (const auto& ns : namespaces) {
        ns_of_file[ns.source].push_back(ns.name);
    }
    size_t width = 0;
    for (const auto& f : tree.files) width = std::max(width, f.rel.size());

    std::vector<std::string> lines;
    lines.reserve(tree.files.size());
    for (const auto& f : tree.files) {
        std::string line = "  ";
        line.append(f.rel);
        if (f.rel.size() < width) line.append(width - f.rel.size(), ' ');
        line.append("  ");
        auto it = ns_of_file.find(f.rel);
        if (it == ns_of_file.end() || it->second.empty()) {
            line.append("—");
        } else {
            for (size_t i = 0; i < it->second.size(); ++i) {
                if (i > 0) line.append(", ");
                line.append(it->second[i]);
            }
        }
        if (!f.import_rels.empty()) {
            line.append("  ← ");
            for (size_t i = 0; i < f.import_rels.size(); ++i) {
                if (i > 0) line.append(", ");
                line.append(f.import_rels[i]);
            }
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

} // namespace maque::codegen
