#include "vex/Module/DependencyGraph.h"
#include <algorithm>
#include <functional>

namespace vex {
DependencyGraph::NodeId DependencyGraph::addModule(std::string_view path,
                                                    ModuleDecl* mod) {
    const std::string key(path);
    auto it = pathToId_.find(key);
    if (it != pathToId_.end()) { idToMod_[it->second] = mod; return it->second; }
    const NodeId id = nextId_++;
    pathToId_.emplace(key, id); idToPath_.emplace(id, key);
    idToMod_.emplace(id, mod); dag_.addNode(id); return id;
}
void DependencyGraph::addEdge(NodeId from, NodeId to) { dag_.addEdge(from, to); }
DependencyGraph::NodeId DependencyGraph::nodeFor(std::string_view path) const {
    auto it = pathToId_.find(std::string(path));
    return it == pathToId_.end() ? NodeId(-1) : it->second;
}
ModuleDecl* DependencyGraph::moduleFor(NodeId id) const {
    auto it = idToMod_.find(id); return it == idToMod_.end() ? nullptr : it->second;
}
bool DependencyGraph::topoSort(std::vector<NodeId>& order) {
    std::vector<NodeId> raw;
    if (!dag_.topoSort(raw)) return false;
    order.assign(raw.rbegin(), raw.rend()); return true;
}
bool DependencyGraph::hasCycle(std::vector<std::string>& cyclePath) {
    cyclePath.clear(); std::unordered_map<NodeId, uint8_t> state;
    std::vector<NodeId> stack;
    std::function<bool(NodeId)> visit = [&](NodeId node) {
        state[node] = 1; stack.push_back(node);
        for (NodeId dep : dag_.successors(node)) {
            if (state[dep] == 1) {
                auto it = std::find(stack.begin(), stack.end(), dep);
                for (; it != stack.end(); ++it) cyclePath.push_back(idToPath_[*it]);
                cyclePath.push_back(idToPath_[dep]); return true;
            }
            if (state[dep] == 0 && visit(dep)) return true;
        }
        stack.pop_back(); state[node] = 2; return false;
    };
    for (const auto& [id, path] : idToPath_)
        if (state[id] == 0 && visit(id)) return true;
    return false;
}
} // namespace vex
