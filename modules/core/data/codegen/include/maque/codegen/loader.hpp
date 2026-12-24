#pragma once

#include "maque/codegen/ir.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace maque::codegen {

class ThreadPool;

inline constexpr std::string_view kSchemaEntryName = "schema.yaml";

// Scan all .yaml/.yml files recursively under root_dir (excluding hidden, generated, node_modules).
// Returned paths are normalized and sorted deterministically (zero kernel canonicalization syscalls).
std::vector<std::filesystem::path> scan_schema_files(const std::filesystem::path& root_dir);

// Load schema directory (entry = <dir>/schema.yaml) or single YAML file.
// When jobs > 1 and dir_mode is true, reads & parses all YAML files in parallel while
// preserving exact deterministic post-order traversal and lazy error reporting for unreachable files.
// If pool != nullptr, reuses its worker threads instead of spawning transient threads.
Result<SchemaTree> load_schema(const std::filesystem::path& schema_arg, unsigned jobs = 0, ThreadPool* pool = nullptr);

// Parse a standalone YAML array of namespace/interface entries (no file source attribution).
Result<std::vector<NamespaceDef>> parse_schema_document(const YamlValue& root);

// Parse and merge all files in a SchemaTree into ordered NamespaceDefs with source attribution.
Result<std::vector<NamespaceDef>> parse_schema_tree(const SchemaTree& tree);

// Parse all plugin `interface` entries from a SchemaTree (or standalone YAML array).
Result<std::vector<InterfaceDef>> parse_interfaces(const SchemaTree& tree);
Result<std::vector<InterfaceDef>> parse_interfaces_from_entries(const std::vector<YamlValue>& entries);

// Format the `--check` file summary table (file -> namespaces <- imports).
std::vector<std::string> schema_file_summary(const SchemaTree& tree,
                                             const std::vector<NamespaceDef>& namespaces);

} // namespace maque::codegen
