#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/scn.schema.json (Draft-07 JSON Schema for .scn scene documents).
std::string gen_scn_json_schema(const std::vector<NamespaceDef>& namespaces,
                                const std::vector<const TypeDef*>& types);

} // namespace maque::codegen
