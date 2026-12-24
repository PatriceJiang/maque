#pragma once

#include "maque/codegen/common.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace maque::codegen {

struct TypeDef;

// Parsed AST for schema type expressions (SCHEMA.md §4):
//   type   := base array*
//   array  := '[' number ']' | '[' ']'
//   base   := scalar | 'string' | 'entity_ref'
//           | 'asset_ref' ('<' type '>')?
//           | 'map' '<' type ',' type '>'
//           | 'optional' '<' type '>'
//           | named
//   named  := identifier ('.' identifier)*
struct TypeNode {
    enum class Cat : uint8_t {
        Scalar,
        String,
        EntityRef,
        AssetRef,
        Map,
        Optional,
        Named,
        ArrayFixed,
        ArrayDyn,
    };

    Cat cat = Cat::Scalar;
    std::string name;                    // Scalar or Named
    uint32_t count = 0;                  // ArrayFixed
    std::unique_ptr<TypeNode> elem;      // ArrayFixed, ArrayDyn
    std::unique_ptr<TypeNode> inner;     // AssetRef (optional), Optional
    std::unique_ptr<TypeNode> key;       // Map
    std::unique_ptr<TypeNode> value;     // Map
    const TypeDef* resolved = nullptr;   // Populated by validator::resolve_types()
};

// Parse a type expression string into a TypeNode AST.
Result<TypeNode> parse_type_expr(std::string_view input);

} // namespace maque::codegen
