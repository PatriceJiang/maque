#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

struct SizeMismatch {
    std::string name;
    uint32_t declared = 0;
    uint32_t computed = 0;
};

struct ValidationResult {
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    std::vector<SizeMismatch> size_mismatches;
};

struct ImportCheckResult {
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
};

// Build name -> TypeDef* lookup tables.
// If errors != nullptr, records duplicate type names instead of failing.
Result<TypeRegistry> build_registry(const std::vector<NamespaceDef>& namespaces,
                                    std::vector<std::string>* errors = nullptr);

// Assign deterministic FNV-1a 32-bit type_id to every type.
void assign_type_ids(std::vector<NamespaceDef>& namespaces);

// Check FNV-1a type_id collisions and MQ_TID_* macro mangling collisions.
std::vector<std::string> validate_type_ids(const std::vector<NamespaceDef>& namespaces);

// Resolve type references, API value types, enum values, POD/size/align layout, and default sanity.
ValidationResult validate(std::vector<NamespaceDef>& namespaces, const TypeRegistry& registry);

// Check orphan schema files, structural import closure coverage, and unused imports.
// Must be called after validate() so TypeNode::resolved pointers are populated.
ImportCheckResult check_schema_imports(const SchemaTree& tree,
                                       const std::vector<NamespaceDef>& namespaces);

// Check plugin interface method uniqueness.
std::vector<std::string> validate_interfaces(const std::vector<InterfaceDef>& interfaces);

} // namespace maque::codegen
