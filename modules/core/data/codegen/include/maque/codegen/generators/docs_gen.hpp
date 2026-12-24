#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/API.md (script APIs, control plane, callbacks, plugin interfaces, module C ABIs).
std::string gen_api_doc(const std::vector<NamespaceDef>& namespaces,
                        const std::vector<InterfaceDef>& interfaces);

// Generate generated/TYPES.md (all reflected structs, enums, aliases with sizes, defaults, attrs, roles).
std::string gen_type_doc(const std::vector<const TypeDef*>& types);

} // namespace maque::codegen
