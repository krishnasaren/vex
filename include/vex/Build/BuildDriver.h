#pragma once

#include <string>

namespace vex {

class BuildDriver {
public:
    static int run(const std::string& manifestPath, bool verbose,
                   const std::string& resourceDir = {});
};

} // namespace vex
