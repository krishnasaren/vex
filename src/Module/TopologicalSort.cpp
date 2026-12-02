#include "vex/Module/TopologicalSort.h"
#include <algorithm>

namespace vex {
void TopologicalSort::addNode(std::string_view node) {
    const std::string key(node);
    edges_.try_emplace(key);
    inDegree_.try_emplace(key, 0);
}

void TopologicalSort::addEdge(std::string_view from, std::string_view to) {
    addNode(from); addNode(to);
    auto& deps = edges_[std::string(from)];
    const std::string dependency(to);
    if (std::find(deps.begin(), deps.end(), dependency) == deps.end()) {
        deps.push_back(dependency);
        // edges_[node] contains the nodes that must be emitted before node.
        // Therefore the ready count belongs to the dependent node, not to
        // the dependency.  Keeping this invariant makes the public contract
        // (dependencies first) explicit and deterministic.
        ++inDegree_[std::string(from)];
    }
}

bool TopologicalSort::sort(std::vector<std::string>& out) {
    out.clear(); cycle_ = false;
    auto degree = inDegree_;
    std::vector<std::string> ready;
    for (const auto& [node, deps] : edges_)
        if (degree[node] == 0) ready.push_back(node);
    std::sort(ready.begin(), ready.end());
    while (!ready.empty()) {
        const std::string node = ready.front();
        ready.erase(ready.begin());
        out.push_back(node);
        for (const auto& [dependent, deps] : edges_) {
            if (std::find(deps.begin(), deps.end(), node) == deps.end()) continue;
            if (--degree[dependent] == 0) {
                ready.push_back(dependent);
                std::sort(ready.begin(), ready.end());
            }
        }
    }
    cycle_ = out.size() != edges_.size();
    return !cycle_;
}
} // namespace vex
