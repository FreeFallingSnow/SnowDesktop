// Included in widget_author_lint.cpp. Keep inferred references advisory:
// executing a package or treating uncertain names as errors would change lint.
struct LuaReference
{
    enum Kind { Unknown, Library, Function, String, Table } kind = Unknown;
    std::string name;
    std::size_t table = 0;
};

class LuaReferences
{
public:
    LuaReferences(const std::vector<Token>& tokens, const std::unordered_set<std::string>& libraries)
        : tokens_(tokens), libraries_(libraries) {}

    void Visit(std::size_t index)
    {
        const auto& token = tokens_[index];
        const auto& name = token.text;
        if (IsSymbol(token, "{")) ++tables_;
        if (IsSymbol(token, "}") && tables_) --tables_;
        if (token.kind != TokenKind::Identifier) return;
        if (name == "end" || name == "until" || name == "else" || name == "elseif")
        {
            if (scopes_.size() > 1) scopes_.pop_back();
        }
        if (name == "function" || name == "then" || name == "else" || name == "do" || name == "repeat")
        {
            scopes_.emplace_back();
            if (name == "function")
            {
                auto i = index + 1;
                while (i < tokens_.size() && !Symbol(i, "(")) ++i;
                for (++i; i < tokens_.size() && !Symbol(i, ")"); ++i)
                    if (tokens_[i].kind == TokenKind::Identifier)
                        scopes_.back()[tokens_[i].text] = {};
            }
            return;
        }
        const bool local = index && tokens_[index - 1].text == "local";
        if (!local && (tables_ || (index && (Symbol(index - 1, ".") || Symbol(index - 1, ":"))))) return;
        if (!Symbol(index + 1, "=") || Symbol(index + 2, "="))
        {
            if (local) scopes_.back()[name] = {};
            return;
        }
        std::size_t next = index + 2;
        auto value = Read(next);
        // Only propagate simple bindings. Calls, arithmetic and conditionals
        // cannot establish an alias from their leading identifier.
        if (value.kind != LuaReference::Table && next < tokens_.size() &&
            !Symbol(next, ";") && (Symbol(next, "(") || Symbol(next, "{") ||
                (tokens_[next].line == tokens_[index + 2].line && tokens_[next].text != "end")))
            value = {};
        if (local) scopes_.back()[name] = std::move(value);
        else
            for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it)
                if (auto found = it->find(name); found != it->end())
                {
                    // A conditional assignment cannot reliably replace an outer binding.
                    found->second = it == scopes_.rbegin() ? std::move(value) : LuaReference{};
                    break;
                }
    }

    bool Shadowed(const std::string& name) const
    {
        return std::any_of(scopes_.begin(), scopes_.end(),
            [&](const auto& scope) { return scope.contains(name); });
    }

    LuaReference Read(std::size_t& cursor, int depth = 0) const
    {
        if (cursor >= tokens_.size() || depth > 12) return {};
        if (Symbol(cursor, "{")) return {LuaReference::Table, {}, cursor};
        LuaReference value;
        if (Symbol(cursor, "("))
        {
            ++cursor;
            value = Read(cursor, depth + 1);
            if (!Symbol(cursor, ")")) return {};
            ++cursor;
        }
        else
        {
            const auto& token = tokens_[cursor++];
            if (token.kind == TokenKind::String) value = {LuaReference::String, token.text};
            else if (token.kind == TokenKind::Identifier) value = Lookup(token.text);
            else return {};
        }
        if (value.kind == LuaReference::String && Symbol(cursor, ".") && Symbol(cursor + 1, "."))
        {
            cursor += 2;
            const auto suffix = Read(cursor, depth + 1);
            if (suffix.kind != LuaReference::String || value.name.size() + suffix.name.size() > 256) return {};
            value.name += suffix.name;
        }
        while (value.kind == LuaReference::Table || value.kind == LuaReference::Library)
        {
            std::string key;
            if (Symbol(cursor, ".") && cursor + 1 < tokens_.size() &&
                tokens_[cursor + 1].kind == TokenKind::Identifier)
            {
                key = tokens_[cursor + 1].text;
                cursor += 2;
            }
            else if (Symbol(cursor, "["))
            {
                auto sub = cursor + 1;
                auto field = Read(sub, depth + 1);
                if (field.kind != LuaReference::String || !Symbol(sub, "]")) return value;
                key = std::move(field.name);
                cursor = sub + 1;
            }
            else break;
            if (value.kind == LuaReference::Library)
                return {LuaReference::Function, value.name + "." + key};
            const auto field = Fields(value.table, depth + 1);
            const auto found = field.find(key);
            if (found == field.end()) return {};
            auto pos = found->second.begin;
            value = Read(pos, depth + 1);
            if (value.kind != LuaReference::Table && pos != found->second.end) return {};
        }
        return value;
    }

    using FieldMap = std::unordered_map<std::string, TokenRange>;
    FieldMap Fields(std::size_t start, int depth = 0) const
    {
        FieldMap result;
        if (depth > 12 || !Symbol(start, "{")) return result;
        std::size_t field = start + 1, nesting = 0;
        for (auto i = field; i < tokens_.size(); ++i)
        {
            if (Symbol(i, "{") || Symbol(i, "(") || Symbol(i, "[")) ++nesting;
            else if (nesting && (Symbol(i, "}") || Symbol(i, ")") || Symbol(i, "]"))) --nesting;
            else if (!nesting && (Symbol(i, ",") || Symbol(i, ";") || Symbol(i, "}")))
            {
                std::string key;
                auto equals = field + 1;
                if (Symbol(field, "["))
                {
                    const auto name = Read(equals, depth + 1);
                    if (name.kind == LuaReference::String && Symbol(equals, "]")) key = name.name;
                    ++equals;
                }
                else if (tokens_[field].kind == TokenKind::Identifier) key = tokens_[field].text;
                if (!key.empty() && equals + 1 < i && Symbol(equals, "=") && !Symbol(equals + 1, "="))
                    result[key] = {equals + 1, i};
                if (Symbol(i, "}")) break;
                field = i + 1;
            }
        }
        return result;
    }

private:
    bool Symbol(std::size_t i, std::string_view s) const
    {
        return i < tokens_.size() && IsSymbol(tokens_[i], s);
    }

    LuaReference Lookup(const std::string& name) const
    {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it)
            if (const auto found = it->find(name); found != it->end()) return found->second;
        if (libraries_.contains(name)) return {LuaReference::Library, name};
        return {};
    }

    const std::vector<Token>& tokens_;
    const std::unordered_set<std::string>& libraries_;
    std::vector<std::unordered_map<std::string, LuaReference>> scopes_{1};
    std::size_t tables_ = 0;
};
