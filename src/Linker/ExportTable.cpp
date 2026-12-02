#include "vex/Linker/ExportTable.h"
#include <fstream>
#include <algorithm>
namespace vex {
bool ExportTable::writeExportList(std::string_view path) const {
    std::vector<std::string> names(exports_.begin(), exports_.end());
    std::sort(names.begin(), names.end());
    std::ofstream out{std::string(path)};
    if (!out) return false;
    for (const auto& name : names) out << name << '\n';
    return static_cast<bool>(out);
}
} // namespace vex
