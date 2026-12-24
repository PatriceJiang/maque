#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/maque.d.ts (TypeScript global ambient declarations for JS/TS scripts).
std::string gen_typescript_dts(const std::vector<NamespaceDef>& namespaces,
                               const std::vector<const TypeDef*>& types);

} // namespace maque::codegen
