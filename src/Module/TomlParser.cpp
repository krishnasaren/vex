#include "vex/Module/TomlParser.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <utility>

namespace vex {
namespace {

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string stripComment(std::string value) {
    bool quoted = false;
    bool escaped = false;
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (c == '"' && !escaped) quoted = !quoted;
        if (c == '#' && !quoted) return value.substr(0, i);
        escaped = c == '\\' && !escaped;
        if (c != '\\') escaped = false;
    }
    return value;
}

bool parseBool(std::string value, bool& result) {
    value = trim(std::move(value));
    if (value == "true") { result = true; return true; }
    if (value == "false") { result = false; return true; }
    return false;
}

std::string parseString(std::string value, bool& ok) {
    value = trim(std::move(value));
    if (value.size() < 2 || value.front() != '"' || value.back() != '"') {
        ok = false;
        return {};
    }
    std::string result;
    result.reserve(value.size() - 2);
    bool escaped = false;
    for (size_t i = 1; i + 1 < value.size(); ++i) {
        const char c = value[i];
        if (escaped) {
            switch (c) {
            case 'n': result.push_back('\n'); break;
            case 'r': result.push_back('\r'); break;
            case 't': result.push_back('\t'); break;
            case '\\': result.push_back('\\'); break;
            case '"': result.push_back('"'); break;
            default: ok = false; return {};
            }
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else {
            result.push_back(c);
        }
    }
    ok = !escaped;
    return ok ? result : std::string{};
}

bool parseStringArray(std::string value, std::vector<std::string>& result) {
    value = trim(std::move(value));
    if (value.size() < 2 || value.front() != '[' || value.back() != ']') return false;
    value = value.substr(1, value.size() - 2);
    if (trim(value).empty()) return true;
    std::string item;
    bool quoted = false;
    bool escaped = false;
    for (size_t i = 0; i <= value.size(); ++i) {
        const char c = i < value.size() ? value[i] : ',';
        if (c == '"' && !escaped) quoted = !quoted;
        if (c == ',' && !quoted) {
            bool ok = false;
            const std::string parsed = parseString(trim(item), ok);
            if (!ok) return false;
            result.push_back(parsed);
            item.clear();
        } else {
            item.push_back(c);
        }
        escaped = c == '\\' && !escaped;
        if (c != '\\') escaped = false;
    }
    return true;
}

bool setString(const std::string& section, const std::string& key,
               const std::string& value, ModuleManifest& manifest,
               std::string& error) {
    bool ok = false;
    const std::string parsed = parseString(value, ok);
    if (!ok) { error = "expected a quoted string"; return false; }

    if (section == "project" || section == "package") {
        if (key == "name") manifest.name = parsed;
        else if (key == "version") manifest.version = parsed;
        else if (key == "description") manifest.description = parsed;
        else if (key == "author" || key == "authors") manifest.author = parsed;
        else if (key == "license") manifest.license = parsed;
        else if (key == "edition") manifest.edition = parsed;
        else manifest.metadata[section + "." + key] = parsed;
        return true;
    }
    if (section == "dependencies" || section == "dev-dependencies" ||
        section == "dependencies.local" || section == "dev-dependencies.local") {
        ManifestDependency dep;
        dep.name = key;
        dep.version = parsed;
        if (section.ends_with(".local")) dep.path = parsed;
        auto& list = section.starts_with("dev-") ? manifest.devDependencies
                                                   : manifest.dependencies;
        list.push_back(std::move(dep));
        return true;
    }
    if (section == "build") {
        if (key == "entry") manifest.build.entry = parsed;
        else if (key == "output") manifest.build.output = parsed;
        else if (key == "type") manifest.build.type = parsed;
        else if (key == "target") manifest.build.target = parsed;
        else if (key == "build_dir") manifest.build.buildDir = parsed;
        else if (key == "sysroot") manifest.build.sysroot = parsed;
        else manifest.metadata[section + "." + key] = parsed;
        return true;
    }
    if (section == "profile.debug" || section == "profile.release") {
        if (key == "optimization") manifest.build.optimization = parsed;
        else manifest.metadata[section + "." + key] = parsed;
        return true;
    }
    if (section == "compiler" || section == "linker" || section == "runtime") {
        manifest.metadata[section + "." + key] = parsed;
        return true;
    }
    manifest.metadata[section + "." + key] = parsed;
    return true;
}

bool parseInlineDependency(const std::string& section, const std::string& key,
                           std::string value, ModuleManifest& manifest,
                           std::string& error) {
    value = trim(std::move(value));
    if (value.size() < 2 || value.front() != '{' || value.back() != '}') {
        error = "expected an inline dependency table";
        return false;
    }
    ManifestDependency dep;
    dep.name = key;
    std::string body = value.substr(1, value.size() - 2);
    std::vector<std::string> fields;
    bool quoted = false;
    size_t begin = 0;
    for (size_t i = 0; i <= body.size(); ++i) {
        if (i < body.size() && body[i] == '"') quoted = !quoted;
        if (i == body.size() || (body[i] == ',' && !quoted)) {
            fields.push_back(trim(body.substr(begin, i - begin)));
            begin = i + 1;
        }
    }
    for (const auto& field : fields) {
        if (field.empty()) continue;
        const size_t eq = field.find('=');
        if (eq == std::string::npos) { error = "malformed dependency field"; return false; }
        const std::string fieldKey = trim(field.substr(0, eq));
        const std::string fieldValue = trim(field.substr(eq + 1));
        bool ok = false;
        if (fieldKey == "version" || fieldKey == "source") {
            const std::string parsed = parseString(fieldValue, ok);
            if (!ok) { error = "dependency " + fieldKey + " must be a string"; return false; }
            if (fieldKey == "version") dep.version = parsed;
            else if (dep.path.empty()) dep.path = parsed;
        } else if (fieldKey == "path") {
            dep.path = parseString(fieldValue, ok);
            if (!ok) { error = "dependency path must be a string"; return false; }
        } else if (fieldKey == "optional") {
            if (!parseBool(fieldValue, dep.optional)) { error = "dependency optional must be boolean"; return false; }
        }
    }
    auto& list = section.starts_with("dev-") ? manifest.devDependencies
                                               : manifest.dependencies;
    list.push_back(std::move(dep));
    return true;
}

bool setValue(const std::string& section, const std::string& key,
              const std::string& value, ModuleManifest& manifest,
              std::string& error) {
    const std::string v = trim(value);
    if (!v.empty() && v.front() == '"')
        return setString(section, key, v, manifest, error);

    bool boolean = false;
    if (parseBool(v, boolean)) {
        if (section == "build") {
            if (key == "debug_info") manifest.build.debugInfo = boolean;
            else if (key == "strip") manifest.build.strip = boolean;
            else if (key == "lto") manifest.build.lto = boolean;
            else if (key == "static_executable") manifest.build.staticLink = boolean;
            else if (key == "polly") manifest.build.enablePolly = boolean;
            else manifest.metadata[section + "." + key] = boolean ? "true" : "false";
        } else if (section == "runtime" && key == "use_runtime") {
            manifest.build.useRuntime = boolean;
        } else {
            manifest.metadata[section + "." + key] = boolean ? "true" : "false";
        }
        return true;
    }

    if (!v.empty() && v.front() == '{' && v.back() == '}' &&
        (section == "dependencies" || section == "dev-dependencies" ||
         section == "dependencies.local" || section == "dev-dependencies.local"))
        return parseInlineDependency(section, key, v, manifest, error);

    if (!v.empty() && v.front() == '[' && v.back() == ']') {
        if (section == "build" && (key == "scripts" || key == "sources")) {
            if (!parseStringArray(v, manifest.build.scripts)) {
                error = "build.scripts must be an array of quoted source paths";
                return false;
            }
            return true;
        }
        manifest.metadata[section + "." + key] = v;
        return true;
    }

    error = "unsupported TOML value (use a quoted string, boolean, or array)";
    return false;
}

} // namespace

Result<ModuleManifest> TomlParser::parse(std::string_view source,
                                         std::string_view filename) {
    ModuleManifest manifest;
    std::istringstream input{std::string(source)};
    std::string line;
    std::string section;
    bool hasPackageTable = false;
    size_t lineNumber = 0;

    while (std::getline(input, line)) {
        ++lineNumber;
        line = trim(stripComment(std::move(line)));
        if (line.empty()) continue;

        if (line.front() == '[' && line.back() == ']') {
            section = trim(line.substr(1, line.size() - 2));
            if (section.empty())
                return Result<ModuleManifest>::err(Error::generic(
                    std::string(filename) + ":" + std::to_string(lineNumber) + ": empty table name"));
            if (section == "package") hasPackageTable = true;
            continue;
        }

        const size_t equals = line.find('=');
        if (equals == std::string::npos || equals == 0) {
            return Result<ModuleManifest>::err(Error::generic(
                std::string(filename) + ":" + std::to_string(lineNumber) + ": expected key = value"));
        }
        const std::string key = trim(line.substr(0, equals));
        if (key.empty()) {
            return Result<ModuleManifest>::err(Error::generic(
                std::string(filename) + ":" + std::to_string(lineNumber) + ": empty key"));
        }
        std::string error;
        if (!setValue(section, key, line.substr(equals + 1), manifest, error)) {
            return Result<ModuleManifest>::err(Error::generic(
                std::string(filename) + ":" + std::to_string(lineNumber) + ": " + error));
        }
    }

    if (manifest.name.empty() && !hasPackageTable)
        return Result<ModuleManifest>::err(Error::generic(
            std::string(filename) + ": missing [project].name"));
    if (manifest.version.empty() && !hasPackageTable)
        return Result<ModuleManifest>::err(Error::generic(
            std::string(filename) + ": missing [project].version"));
    if (!hasPackageTable && manifest.build.type == "executable" && manifest.build.entry.empty())
        return Result<ModuleManifest>::err(Error::generic(
            std::string(filename) + ": executable [build].entry must not be empty"));
    if (!hasPackageTable && manifest.build.type != "executable" && !manifest.build.entry.empty())
        return Result<ModuleManifest>::err(Error::generic(
            std::string(filename) + ": library [build].entry must be omitted"));
    return Result<ModuleManifest>::ok(std::move(manifest));
}

} // namespace vex
