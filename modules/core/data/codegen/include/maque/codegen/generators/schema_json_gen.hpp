#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/maque_schema.json (streaming 2-space-indented canonical schema JSON).
// tree may be nullptr when invoked outside directory mode.
std::string gen_schema_json(const std::vector<NamespaceDef>& namespaces,
                            const std::vector<const TypeDef*>& types,
                            const SchemaTree* tree);

} // namespace maque::codegen
