#include "maque/codegen/type_expr.hpp"

#include "maque/codegen/common.hpp"

#include <charconv>
#include <vector>

namespace maque::codegen {

namespace {

struct Token {
    enum class Kind : uint8_t { Symbol, Number, Ident };
    Kind kind;
    char sym = 0;
    uint32_t number = 0;
    std::string_view ident;
};

Result<std::vector<Token>> tokenize_type(std::string_view text) {
    std::vector<Token> tokens;
    tokens.reserve(8);
    size_t i = 0;
    const size_t n = text.size();

    while (i < n) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') {
            ++i;
            continue;
        }
        if (c == '<' || c == '>' || c == '[' || c == ']' || c == ',') {
            tokens.push_back({Token::Kind::Symbol, static_cast<char>(c), 0, {}});
            ++i;
            continue;
        }
        if (c >= '0' && c <= '9') {
            size_t start = i;
            while (i < n && text[i] >= '0' && text[i] <= '9') ++i;
            uint32_t val = 0;
            auto [ptr, ec] = std::from_chars(text.data() + start, text.data() + i, val);
            if (ec != std::errc{} || ptr != text.data() + i) {
                return make_err("invalid array length in type expression \"" + std::string(text) + "\"");
            }
            tokens.push_back({Token::Kind::Number, 0, val, {}});
            continue;
        }
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_') {
            size_t start = i;
            ++i;
            while (i < n) {
                unsigned char ch = static_cast<unsigned char>(text[i]);
                if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '.') {
                    ++i;
                } else {
                    break;
                }
            }
            tokens.push_back({Token::Kind::Ident, 0, 0, text.substr(start, i - start)});
            continue;
        }
        return make_err("cannot tokenize type expression near \"" + std::string(text.substr(i)) + "\"");
    }
    return tokens;
}

class TypeExprParser {
public:
    TypeExprParser(std::string_view input, const std::vector<Token>& tokens)
        : input_(input), tokens_(tokens) {}

    Result<TypeNode> parse() {
        auto result = parse_type();
        if (!result) return result;
        if (pos_ != tokens_.size()) {
            return make_err("trailing tokens in type expression \"" + std::string(input_) + "\"");
        }
        return result;
    }

private:
    std::string_view input_;
    const std::vector<Token>& tokens_;
    size_t pos_ = 0;

    const Token* peek() const noexcept {
        return pos_ < tokens_.size() ? &tokens_[pos_] : nullptr;
    }

    const Token* next() noexcept {
        return pos_ < tokens_.size() ? &tokens_[pos_++] : nullptr;
    }

    bool peek_sym(char sym) const noexcept {
        const Token* t = peek();
        return t != nullptr && t->kind == Token::Kind::Symbol && t->sym == sym;
    }

    Status expect_sym(char sym) {
        if (!peek_sym(sym)) {
            return make_err("expected \"" + std::string(1, sym) + "\" in type expression \"" +
                            std::string(input_) + "\"");
        }
        ++pos_;
        return {};
    }

    Result<TypeNode> parse_base() {
        const Token* t = next();
        if (!t) {
            return make_err("unexpected end of type expression \"" + std::string(input_) + "\"");
        }
        if (t->kind == Token::Kind::Number) {
            return make_err("unexpected number in type expression \"" + std::string(input_) + "\"");
        }
        if (t->kind == Token::Kind::Ident) {
            std::string_view name = t->ident;
            if (is_scalar(name)) {
                TypeNode node;
                node.cat = TypeNode::Cat::Scalar;
                node.name = std::string(name);
                return node;
            }
            if (name == "string") {
                TypeNode node;
                node.cat = TypeNode::Cat::String;
                return node;
            }
            if (name == "entity_ref") {
                TypeNode node;
                node.cat = TypeNode::Cat::EntityRef;
                return node;
            }
            if (name == "asset_ref") {
                TypeNode node;
                node.cat = TypeNode::Cat::AssetRef;
                if (peek_sym('<')) {
                    if (auto st = expect_sym('<'); !st) return make_err(st.error());
                    auto inner = parse_type();
                    if (!inner) return make_err(inner.error());
                    node.inner = std::make_unique<TypeNode>(std::move(*inner));
                    if (auto st = expect_sym('>'); !st) return make_err(st.error());
                }
                return node;
            }
            if (name == "map") {
                if (auto st = expect_sym('<'); !st) return make_err(st.error());
                TypeNode node;
                node.cat = TypeNode::Cat::Map;
                auto k = parse_type();
                if (!k) return make_err(k.error());
                node.key = std::make_unique<TypeNode>(std::move(*k));
                if (auto st = expect_sym(','); !st) return make_err(st.error());
                auto v = parse_type();
                if (!v) return make_err(v.error());
                node.value = std::make_unique<TypeNode>(std::move(*v));
                if (auto st = expect_sym('>'); !st) return make_err(st.error());
                return node;
            }
            if (name == "optional") {
                if (auto st = expect_sym('<'); !st) return make_err(st.error());
                TypeNode node;
                node.cat = TypeNode::Cat::Optional;
                auto inner = parse_type();
                if (!inner) return make_err(inner.error());
                node.inner = std::make_unique<TypeNode>(std::move(*inner));
                if (auto st = expect_sym('>'); !st) return make_err(st.error());
                return node;
            }
            if (!is_dotted_ident(name)) {
                return make_err("invalid named type \"" + std::string(name) + "\"");
            }
            TypeNode node;
            node.cat = TypeNode::Cat::Named;
            node.name = std::string(name);
            return node;
        }
        return make_err("unexpected token in type expression \"" + std::string(input_) + "\"");
    }

    Result<TypeNode> parse_type() {
        auto base = parse_base();
        if (!base) return base;
        TypeNode node = std::move(*base);
        while (peek_sym('[')) {
            if (auto st = expect_sym('['); !st) return make_err(st.error());
            const Token* t = peek();
            if (peek_sym(']')) {
                if (auto st = expect_sym(']'); !st) return make_err(st.error());
                TypeNode arr;
                arr.cat = TypeNode::Cat::ArrayDyn;
                arr.elem = std::make_unique<TypeNode>(std::move(node));
                node = std::move(arr);
            } else if (t && t->kind == Token::Kind::Number) {
                uint32_t count = next()->number;
                if (auto st = expect_sym(']'); !st) return make_err(st.error());
                if (count == 0) {
                    return make_err("array length must be > 0 in \"" + std::string(input_) + "\"");
                }
                TypeNode arr;
                arr.cat = TypeNode::Cat::ArrayFixed;
                arr.count = count;
                arr.elem = std::make_unique<TypeNode>(std::move(node));
                node = std::move(arr);
            } else {
                return make_err("expected array length or \"]\" in \"" + std::string(input_) + "\"");
            }
        }
        return node;
    }
};

} // namespace

Result<TypeNode> parse_type_expr(std::string_view input) {
    auto tokens = tokenize_type(input);
    if (!tokens) return make_err(tokens.error());
    TypeExprParser parser(input, *tokens);
    return parser.parse();
}

} // namespace maque::codegen
