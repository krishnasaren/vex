#include "vex/Optimizer/OptLevel.h"
namespace vex {
OptLevel optLevelFromInt(int n) {
    if (n <= 0) return OptLevel::O0;
    if (n == 1) return OptLevel::O1;
    if (n == 2) return OptLevel::O2;
    return OptLevel::O3;
}
} // namespace vex
