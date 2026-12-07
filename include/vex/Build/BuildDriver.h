#pragma once

#include <string>

namespace vex {

class BuildDriver {
public:
    static int run(const std::string& manifestPath, bool verbose);
};

} // namespace vex
