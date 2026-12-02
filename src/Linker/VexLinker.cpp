#include "vex/Linker/VexLinker.h"

#include "lld/Common/Driver.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>

LLD_HAS_DRIVER(elf);
LLD_HAS_DRIVER(coff);
LLD_HAS_DRIVER(macho);
LLD_HAS_DRIVER(mingw);
LLD_HAS_DRIVER(wasm);

namespace vex {

std::string VexLinker::flavorForTriple(std::string_view triple) {
    if (triple.find("windows") != std::string_view::npos ||
        triple.find("mingw") != std::string_view::npos)
        return "mingw";
    if (triple.find("darwin") != std::string_view::npos ||
        triple.find("apple") != std::string_view::npos)
        return "darwin";
    if (triple.find("wasm") != std::string_view::npos)
        return "wasm";
    return "elf";
}

std::vector<std::string> VexLinker::buildArgs(const LinkerOptions& opts) {
    std::vector<std::string> args;
    args.emplace_back("vexl");
    args.emplace_back("-o");
    args.emplace_back(opts.outputPath);
    if (opts.shared) args.emplace_back("--shared");
    if (opts.static_) args.emplace_back("--static");
    if (!opts.sysroot.empty()) {
        args.emplace_back("--sysroot=" + opts.sysroot);
    }
    if (opts.pie) args.emplace_back("-pie");
    if (opts.lto) args.emplace_back("-plugin-opt=O2");
    if (!opts.soname.empty()) { args.emplace_back("-soname"); args.emplace_back(opts.soname); }
    if (!opts.rpath.empty()) { args.emplace_back("-rpath"); args.emplace_back(opts.rpath); }
    if (!opts.entryPoint.empty()) { args.emplace_back("-e"); args.emplace_back(opts.entryPoint); }
    for (const auto& path : opts.libraryPaths) { args.emplace_back("-L" + path); }
    if (!opts.startupObjects.empty()) {
        args.emplace_back("--undefined=_start");
        for (const auto& startup : opts.startupObjects) args.emplace_back(startup);
    }
    for (const auto& object : opts.inputObjects) args.emplace_back(object);
    for (const auto& library : opts.libraries) args.emplace_back("-l" + library);
    args.insert(args.end(), opts.extraFlags.begin(), opts.extraFlags.end());
    return args;
}

bool VexLinker::link(const LinkerOptions& opts) {
    auto strings = buildArgs(opts);
    std::vector<const char*> args;
    args.reserve(strings.size());
    for (const auto& arg : strings) args.push_back(arg.c_str());

    const std::string flavor = opts.flavor.empty() ? flavorForTriple(opts.target) : opts.flavor;
    lld::Flavor lldFlavor = lld::Gnu;
    if (flavor == "mingw") lldFlavor = lld::MinGW;
    else if (flavor == "darwin") lldFlavor = lld::Darwin;
    else if (flavor == "wasm") lldFlavor = lld::Wasm;

    // lldMain uses argv[0] only to select the in-process driver. These are
    // labels, not executable paths, and no process is spawned here.
    switch (lldFlavor) {
    case lld::MinGW: strings[0] = "ld.lld"; break;
    case lld::Darwin: strings[0] = "ld64.lld"; break;
    case lld::Wasm: strings[0] = "wasm-ld"; break;
    case lld::WinLink: strings[0] = "lld-link"; break;
    default: strings[0] = "ld.lld"; break;
    }
    args.clear();
    args.reserve(strings.size());
    for (const auto& arg : strings) args.push_back(arg.c_str());

    const lld::DriverDef drivers[] = {
        {lld::Gnu, &lld::elf::link},
        {lld::MinGW, &lld::mingw::link},
        {lld::Darwin, &lld::macho::link},
        {lld::Wasm, &lld::wasm::link},
        {lld::WinLink, &lld::coff::link},
    };
    const auto result = lld::lldMain(args, llvm::outs(), llvm::errs(), drivers);
    if (opts.verbose)
        llvm::errs() << "vexl: LLD flavor " << static_cast<int>(lldFlavor)
                     << ", return code " << result.retCode << "\n";
    return result.retCode == 0;
}

} // namespace vex
