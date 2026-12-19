#pragma once
// include/vex/Core/ComptimeEnv.h
//
// Compile-time variables (RULE CT10): #OS, #ARCH, #DEBUG, #RELEASE, #TARGET and the
// user defines passed with -D NAME[=value]. Read by the parser to resolve #if blocks
// and #NAME expressions before any later phase sees the AST.

#include "vex/Core/Platform.h"
#include "vex/Core/VexContext.h"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>

namespace vex {

class ComptimeEnv {
public:
    using Value = std::variant<bool, int64_t, std::string>;

    static ComptimeEnv& global() {
        static ComptimeEnv env;
        return env;
    }

    void set(std::string name, Value value) { vars_[std::move(name)] = std::move(value); }

    const Value* find(std::string_view name) const {
        auto it = vars_.find(std::string(name));
        return it == vars_.end() ? nullptr : &it->second;
    }

    // Rebuilds the built-in variables from the compiler options, then applies -D defines.
    void configure(const CompilerOptions& opts) {
        vars_.clear();
        set("OS", std::string(targetOSName(opts.targetOS)));
        set("ARCH", std::string(targetArchName(opts.targetArch)));
        set("TARGET", opts.targetString());
        const bool optimized = opts.optLevel == CompilerOptions::OptLevel::O2 ||
                               opts.optLevel == CompilerOptions::OptLevel::O3 ||
                               opts.optLevel == CompilerOptions::OptLevel::Os;
        set("DEBUG", opts.emitDebugInfo || opts.optLevel == CompilerOptions::OptLevel::O0);
        set("RELEASE", optimized);
        for (const auto& def : opts.defines) {
            const auto eq = def.find('=');
            const std::string name = def.substr(0, eq);
            if (name.empty()) continue;
            if (eq == std::string::npos) { set(name, true); continue; }
            const std::string text = def.substr(eq + 1);
            if (text == "true")  { set(name, true);  continue; }
            if (text == "false") { set(name, false); continue; }
            char* end = nullptr;
            const long long n = std::strtoll(text.c_str(), &end, 0);
            if (!text.empty() && end && *end == '\0') set(name, static_cast<int64_t>(n));
            else                                      set(name, text);
        }
    }

private:
    std::unordered_map<std::string, Value> vars_;
};

} // namespace vex
