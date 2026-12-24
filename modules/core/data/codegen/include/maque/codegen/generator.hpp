#pragma once

#include "maque/codegen/ir.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace maque::codegen {

class ThreadPool;

struct CodegenContext {
    const SchemaTree* tree = nullptr;
    const std::vector<NamespaceDef>& namespaces;
    const std::vector<InterfaceDef>& interfaces;
    const std::vector<const TypeDef*>& sorted_types;
};

struct GeneratedFile {
    std::string rel_path;
    std::string content;
};

struct WriteStats {
    size_t total = 0;
    size_t written = 0;
    size_t unchanged = 0;
};

// Generate all output files in deterministic order.
// Uses a work-stealing thread pool when jobs != 1 (jobs == 0 selects min(hw_threads, 8)).
Result<std::vector<GeneratedFile>> generate_all(const CodegenContext& ctx, unsigned jobs = 0, ThreadPool* pool = nullptr);

// Write all generated files idempotently and atomically to out_dir (parallelized when jobs != 1).
Result<WriteStats> write_generated_files(const std::filesystem::path& out_dir,
                                         const std::vector<GeneratedFile>& files,
                                         unsigned jobs = 0,
                                         ThreadPool* pool = nullptr);

} // namespace maque::codegen
