#include "docs.h"

#include "common/json_value.h"
#include "platform/application_version.h"
#include "widget/api/widget_api_registry.h"
#include "widget/api/widget_system_contract_json.h"
#include "widget/api/widget_view_contract_json.h"

#include <windows.h>

#include <algorithm>
#include <initializer_list>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace snowdesktop::authoring
{
namespace
{
struct Guidance
{
    const char* key;
    const char* summary;
    const char* advice;
};

constexpr Guidance guidance[] = {
#include "widget/authoring/widget_author_docs.inc"
};

using TextMap = std::map<std::string, std::string, std::less<>>;

struct Entry
{
    std::string kind, name, summary, details;
};

std::string Lower(std::string text)
{
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return text;
}

std::string ReadDeclarations()
{
    const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(101), RT_RCDATA);
    const auto bytes = resource ? SizeofResource(nullptr, resource) : 0;
    const auto data = resource ? LoadResource(nullptr, resource) : nullptr;
    const auto* text = data ? static_cast<const char*>(LockResource(data)) : nullptr;
    if (!text || !bytes) throw std::runtime_error("Embedded Lua declarations unavailable");
    return {text, bytes};
}

struct Declarations
{
    TextMap functions, types, properties;

    Declarations()
    {
        std::istringstream lines(ReadDeclarations());
        std::string line, type, notes;
        while (std::getline(lines, line))
        {
            if (line.ends_with('\r')) line.pop_back();
            if (line.starts_with("---@class ") || line.starts_with("---@alias "))
            {
                type = line.substr(10, line.find_first_of(" :<", 10) - 10);
                types[type] = line.substr(4) + "\n";
                notes.clear();
            }
            else if (!type.empty() && (line.starts_with("---@field ") || line.starts_with("---|")))
            {
                types[type] += "  " + line.substr(4) + "\n";
                if (type == "SnowViewNodeOptions" && line.starts_with("---@field "))
                    properties[line.substr(10, line.find_first_of("? ", 10) - 10)] = line.substr(10);
            }
            else if (line.starts_with("function "))
            {
                const auto name = line.substr(9, line.find('(') - 9);
                functions[name] = line.substr(9, line.rfind(')') - 8) + "\n" + notes;
                notes.clear();
                type.clear();
            }
            else if (line.starts_with("---"))
            {
                // Named topic/task overloads are already individual catalog entries.
                if (!line.starts_with("---@overload fun(topic:") &&
                    !line.starts_with("---@overload fun(name:") && line.size() < 500)
                    notes += "  " + line.substr(line.starts_with("---@") ? 4 : 3) + "\n";
            }
            else
            {
                notes.clear();
                type.clear();
            }
        }
    }
};

const JsonValue& Field(const JsonValue& value, std::string_view key)
{
    if (const auto* result = value.Find(key)) return *result;
    throw std::runtime_error("Missing contract field " + std::string(key));
}

JsonValue Contract(const std::string& encoded)
{
    JsonValue value;
    if (!ParseJson(encoded, value) || !Field(value, "ok").boolean)
        throw std::runtime_error("Invalid built-in contract");
    return value;
}

std::string Format(const JsonValue& value)
{
    if (value.IsString()) return value.string;
    if (value.IsBoolean()) return value.boolean ? "true" : "false";
    if (value.IsNumber())
    {
        std::ostringstream number;
        number << value.number;
        return number.str();
    }
    std::string text;
    if (value.IsArray())
    {
        for (const auto& item : value.array)
            text += (text.empty() ? "" : ", ") + Format(item);
    }
    if (value.IsObject())
    {
        TextMap fields;
        for (const auto& [key, child] : value.object) fields[key] = Format(child);
        for (const auto& [key, child] : fields)
            if (!child.empty()) text += (text.empty() ? "" : "\n") + key + "=" + child;
    }
    return text;
}

std::string DescribeHistory(const JsonValue& history)
{
    if (history.IsNull()) return "No shared history for this topic.\n";
    std::string text = "History  ";
    if (Field(history, "requiresIncludeDetails").boolean) text += "subscribe with includeDetails=true, then ";
    text += Field(history, "requiresAdapterId").boolean
        ? "handle:history({adapterId = adapter.id})" : "handle:history()";
    text += " via " + Field(history, "feature").string;
    const auto& feature = Field(history, "topicFeature");
    if (feature.IsString()) text += " + " + feature.string;
    text += "\n  value = " + Field(history, "value").string;
    const auto& secondary = Field(history, "secondary");
    if (secondary.IsString()) text += ", secondary = " + secondary.string;
    return text + "\n  " + Format(Field(history, "maxPoints")) + " points max, window " +
        Format(Field(history, "windowMs")) + " ms, bucket " + Format(Field(history, "bucketMs")) +
        " ms. Preserve missing values as gaps. Empty preview or cold cache is normal.\n";
}

struct Catalog
{
    std::vector<Entry> entries;
    std::vector<std::string> issues;
    std::map<std::string, Guidance, std::less<>> guidanceByKey;
    TextMap linkedUses;
    TextMap linkedDescriptions;
    Declarations lua;

    Entry& Add(std::string kind, std::string name, std::string from = {})
    {
        auto& entry = entries.emplace_back(Entry{std::move(kind), std::move(name), {}, {}});
        const auto key = entry.kind + " " + entry.name;
        const auto it = guidanceByKey.find(from.empty() ? key : from);
        if (it != guidanceByKey.end())
        {
            entry.summary = it->second.summary;
            if (*it->second.advice) entry.details = std::string(it->second.advice) + "\n";
        }
        return entry;
    }

    void Link(const std::string& id, const Entry& entry)
    {
        if (id.empty()) return;
        auto& uses = linkedUses[id];
        if (!uses.empty()) uses += ", ";
        uses += entry.kind + "/" + entry.name;
        linkedDescriptions.try_emplace(id, entry.summary);
    }

    void AddFunctions(const JsonValue& system)
    {
        TextMap related;
        for (const auto& function : Field(system, "functions").array)
            related[Field(function, "name").string] = Field(function, "feature").string;
        for (const auto& function : widget_api::PublicApiFunctionContracts())
        {
            const auto name = std::string(function.library) + "." + function.name;
            auto& entry = Add("function", name);
            if (const auto it = lua.functions.find(name); it != lua.functions.end())
                entry.details += it->second;
            else issues.push_back("Missing Lua signature for " + name);
            if (function.requiredPermission)
                entry.details += std::string("Permission  ") + function.requiredPermission + "\n";
            if (related.contains(name))
            {
                entry.details += "Feature  " + related[name] + "\n";
                Link(related[name], entry);
            }
            if (!related.contains(name) || related[name] != name) Link(name, entry);
        }
    }

    void AddOperations(const JsonValue& system, bool topic)
    {
        for (const auto& item : Field(system, topic ? "dataTopics" : "tasks").array)
        {
            const auto& name = Field(item, "name").string;
            auto& entry = Add(topic ? "topic" : "task", name);
            const auto& feature = Field(item, "feature").string;
            Link(feature, entry);
            auto& out = entry.details;
            const auto& argument = Field(item, topic ? "optionsType" : "argumentsType").string;
            const auto& result = Field(item, topic ? "valueType" : "resultType").string;
            out += topic ? "data.subscribe(\"" : "task.start(\"";
            out += name + "\"";
            if (!argument.empty()) out += topic ? ", options" : ", arguments";
            out += topic ? ") -> handle, handle:value().value" : ") -> task ID, completion";
            if (!result.empty()) out += " (" + result + ")";
            out += "\nFeature  " + feature;
            if (const auto& p = Field(item, "permission"); p.IsString()) out += "   Permission  " + p.string;
            out += "   Preview  " + Field(item, "preview").string + "\n";
            if (topic)
            {
                out += "Minimum interval " + Format(Field(item, "minimumIntervalMs")) + " ms";
                if (Field(item, "supportsHiddenContinue").boolean)
                    out += ", hidden interval " + Format(Field(item, "hiddenIntervalMs")) + " ms";
                else out += ", no hidden continuation";
                out += ".\n" + DescribeHistory(Field(item, "history"));
            }
            else
            {
                if (Field(item, "requiresTrustedGesture").boolean)
                    out += "Start from a trusted user gesture. ";
                out += "Concurrent limit per instance  " + Format(Field(item, "maximumPerInstance")) + "\n";
            }
            for (const auto* type : {&argument, &result})
            {
                if (type->empty()) continue;
                const auto it = lua.types.find(*type);
                if (it != lua.types.end()) out += it->second;
                else out += "Type  " + *type + "\n";
            }
        }
    }

    void AddViews()
    {
        const auto view = Contract(widget_runtime::SerializeViewContractJson());
        TextMap appliesTo, triggers;
        for (const auto& node : Field(view, "nodes").array)
        {
            const auto& name = Field(node, "name").string;
            for (auto& item : entries)
                if (item.kind == "function" && item.name == "view." + name)
                    item.details += "Properties and events  docs node/" + name + "\n";
            auto& entry = Add("node", name, "function view." + name);
            const auto& feature = Field(node, "feature").string;
            Link(feature, entry);
            entry.details += "view." + name + "(options)   Feature  " + feature +
                "   Children  " + Field(node, "childPolicy").string + "\n";
            std::string required, optional;
            for (const auto& p : Field(node, "properties").array)
            {
                const auto& key = Field(p, "name").string;
                const bool needed = Field(p, "required").boolean;
                (needed ? required : optional) += " " + key;
                const auto& value = Field(Field(p, "default"), "expression").string;
                appliesTo[key] += " " + name + (needed ? "*" : value.empty() ? "" : "=" + value);
            }
            entry.details += "Required" + required + "\nOptional" + optional + "\n";
            const auto& events = Field(node, "events");
            if (!events.array.empty()) entry.details += "Events  " + Format(events) + "\n";
            for (const auto& event : events.array) triggers[event.string] += " " + name;
        }
        for (const auto& p : Field(view, "properties").array)
        {
            const auto& name = Field(p, "name").string;
            auto& entry = Add("property", name);
            if (lua.properties.contains(name)) entry.details += lua.properties[name] + "\n";
            entry.details += "Type  " + Field(p, "type").string;
            if (const auto& values = Field(p, "enumValues"); !values.array.empty())
                entry.details += "  " + Format(values);
            if (const auto& range = Field(p, "numericRange"); range.IsObject())
                entry.details += "  " + Format(Field(range, "minimum")) + ".." + Format(Field(range, "maximum"));
            entry.details += "\nNodes (* required, = default)" + appliesTo[name] +
                "\nEffects  " + Format(Field(p, "effects")) + "\n";
        }
        for (const auto& e : Field(view, "events").array)
        {
            const auto& name = Field(e, "name").string;
            auto& entry = Add("event", name);
            entry.details += "Payload  " + Field(e, "payload").string + "\nListen on" + triggers[name] + "\n";
        }
        for (const auto& [key, description] : std::initializer_list<std::pair<std::string, std::string>>{
            {"limits", "Budget nodes, text, resources and layout depth."},
            {"transitions", "Check supported motion and timing before animating changes."},
            {"preview", "Inspect the preview environment for declarative views."},
            {"directionality", "Resolve reading direction and bidirectional layout."},
            {"validation", "Interpret view validation failures and diagnostic codes."}})
            entries.push_back({"view", key, description, Format(Field(view, key)) + "\n"});
    }

    void AddFeatures()
    {
        for (const auto id : widget_api::HostFeatures())
        {
            auto& e = Add("feature", std::string(id));
            if (e.summary.empty()) e.summary = linkedDescriptions[e.name];
            e.details += "Probe  widget.hasFeature(\"" + e.name + "\")\n";
            if (linkedUses.contains(e.name)) e.details += "Used by  " + linkedUses[e.name] + "\n";
        }
    }

    Catalog()
    {
        for (const auto& hint : guidance)
            if (!guidanceByKey.emplace(hint.key, hint).second)
                issues.push_back(std::string("Duplicate guidance for ") + hint.key);
        const auto system = Contract(widget_api::SerializeSystemCapabilityContractJson());
        AddFunctions(system);
        AddOperations(system, true);
        AddOperations(system, false);
        AddViews();
        AddFeatures();
        for (const auto& [name, body] : lua.types)
            entries.push_back({"type", name, body.substr(0, body.find('\n')), body});

        for (const auto& entry : entries)
        {
            const auto key = entry.kind + " " + entry.name;
            if (entry.summary.empty() || entry.details.empty()) issues.push_back("Missing docs for " + key);
            if ((entry.kind == "function" || entry.kind == "topic" || entry.kind == "task") &&
                guidanceByKey.contains(key) && !*guidanceByKey.at(key).advice)
                issues.push_back("Missing call guidance for " + key);
            guidanceByKey.erase(key);
        }
        for (const auto& item : guidanceByKey) issues.push_back("Stale guidance for " + item.first);
    }
};

void PrintUsage()
{
    std::cout << "docs                            index of kinds and namespaces\n"
                 "docs --list [kind [prefix]]     names and short descriptions\n"
                 "docs --search words...          match all terms, ignoring ASCII case\n"
                 "docs [kind/]name ...            exact details for one or more entries\n"
                 "docs --all [kind]               full entries (large)\n"
                 "docs --check                    report missing or stale guidance\n";
}

void PrintIndex(const Catalog& catalog)
{
    std::map<std::string, std::size_t> counts;
    std::map<std::string, std::set<std::string>> prefixes;
    for (const auto& entry : catalog.entries)
    {
        ++counts[entry.kind];
        const auto dot = entry.name.find('.');
        if (dot != std::string::npos) prefixes[entry.kind].insert(entry.name.substr(0, dot));
    }
    for (const auto& [kind, count] : counts)
    {
        std::cout << kind << " (" << count << ")";
        for (const auto& prefix : prefixes[kind]) std::cout << " " << prefix;
        std::cout << '\n';
    }
}

void PrintEntry(const Entry& entry, bool detail)
{
    std::cout << entry.kind << '/' << entry.name << "  " << entry.summary << '\n';
    if (detail) std::cout << entry.details << '\n';
}

int Query(const Catalog& catalog, std::span<const std::string> args)
{
    std::cout << "snowwidget " << ApplicationVersion() << "  authoring revision "
              << SNOWDESKTOP_WIDGET_SKILL_REVISION << '\n';
    if (!catalog.issues.empty() && (args.empty() || args.front() != "--check"))
        std::cerr << "Incomplete documentation (" << catalog.issues.size()
                  << " issues). Run docs --check before inferring support.\n";
    if (args.empty())
    {
        PrintIndex(catalog);
        PrintUsage();
        return 0;
    }
    const auto& mode = args.front();
    if (mode == "--check" && args.size() == 1)
    {
        PrintIndex(catalog);
        for (const auto& issue : catalog.issues) std::cerr << issue << '\n';
        std::cout << "Documentation issues  " << catalog.issues.size() << '\n';
        return catalog.issues.empty() ? 0 : 1;
    }
    if ((mode == "--list" && args.size() <= 3) || (mode == "--all" && args.size() <= 2) ||
        (mode == "--search" && args.size() >= 2))
    {
        const bool search = mode == "--search";
        std::size_t count = 0;
        for (const auto& e : catalog.entries)
        {
            if (search)
            {
                auto haystack = Lower(e.name + " " + e.summary + " " + e.details);
                if (!std::all_of(args.begin() + 1, args.end(), [&](const auto& term) {
                        return !term.empty() && haystack.find(Lower(term)) != std::string::npos;
                    })) continue;
            }
            else if ((args.size() >= 2 && args[1] != e.kind) ||
                (args.size() == 3 && !e.name.starts_with(args[2]))) continue;
            PrintEntry(e, mode == "--all");
            ++count;
        }
        if (count) return 0;
        std::cerr << "No matches in this index. Try docs or a shorter term.\n";
        return 1;
    }
    if (mode.starts_with("--"))
    {
        PrintUsage();
        return mode == "--help" && args.size() == 1 ? 0 : 2;
    }
    int status = 0;
    for (const auto& requested : args)
    {
        bool found = false;
        for (const auto& entry : catalog.entries)
        {
            if (requested != entry.name && requested != entry.kind + "/" + entry.name) continue;
            PrintEntry(entry, true);
            found = true;
        }
        if (!found)
        {
            std::cerr << "Unknown entry " << requested << ". Try docs --search or docs --list.\n";
            status = 1;
        }
    }
    return status;
}
}

int RunDocs(std::span<const std::string> arguments)
{
    try
    {
        return Query(Catalog{}, arguments);
    }
    catch (const std::exception& error)
    {
        std::cerr << "Cannot read built-in documentation: " << error.what() << '\n';
        return 1;
    }
}
}
