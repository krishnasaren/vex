#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>

namespace {

void printUsage() {
    std::cout << "vpm - VEX package manager\n\n"
              << "Usage:\n"
              << "  vpm create <package-dir>\n"
              << "  vpm pack <package-dir> <output-dir>\n"
              << "  vpm install <package-dir> <project-packages-dir>\n"
              << "  vpm publish <package-dir> <registry-dir>\n"
              << "  vpm download <package-name> <registry-dir> [project-root]\n";
}

bool copyPackage(const std::filesystem::path& source,
                 const std::filesystem::path& destination) {
    std::error_code ec;
    if (!std::filesystem::is_directory(source, ec)) return false;
    std::filesystem::create_directories(destination, ec);
    if (ec) return false;
    std::filesystem::copy(source, destination,
                          std::filesystem::copy_options::recursive |
                          std::filesystem::copy_options::overwrite_existing,
                          ec);
    return !ec;
}

int createPackage(const std::filesystem::path& packageDir) {
    std::error_code ec;
    std::filesystem::create_directories(packageDir, ec);
    if (ec) return 1;
    const auto manifest = packageDir / "vexbuild.toml";
    if (!std::filesystem::exists(manifest, ec)) {
        std::ofstream out(manifest);
        if (!out) return 1;
        out << "[project]\n"
               "name = \"my_package\"\n"
               "version = \"0.1.0\"\n"
               "\n[package]\n"
               "type = \"source\"\n\n"
               "[build]\n"
               "type = \"static\"\n"
               "source_dir = \".\"\n"
               "output = \"lib/libmy_package.vxa\"\n";
    }
    std::cout << "created package at " << packageDir << '\n';
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::string_view(argv[1]) == "--help" ||
        std::string_view(argv[1]) == "-h") {
        printUsage();
        return argc < 2 ? 1 : 0;
    }

    const std::string_view command = argv[1];
    if (command == "create" && argc == 3)
        return createPackage(argv[2]);

    if ((command == "pack" || command == "install" || command == "publish") &&
        argc == 4) {
        const std::filesystem::path source = argv[2];
        const std::filesystem::path destination =
            std::filesystem::path(argv[3]) / source.filename();
        if (!copyPackage(source, destination)) {
            std::cerr << "vpm: unable to copy package " << source << '\n';
            return 1;
        }
        std::cout << (command == "publish" ? "published " : "installed ")
                  << destination << '\n';
        return 0;
    }

    if (command == "download" && (argc == 4 || argc == 5)) {
        const std::filesystem::path source =
            std::filesystem::path(argv[3]) / argv[2];
        const std::filesystem::path projectRoot = argc == 5
            ? std::filesystem::path(argv[4])
            : std::filesystem::current_path();
        const std::filesystem::path packagesDirectory = projectRoot / "packages";
        const std::filesystem::path destination =
            packagesDirectory / argv[2];
        std::error_code createError;
        std::filesystem::create_directories(packagesDirectory, createError);
        if (createError) {
            std::cerr << "vpm: cannot create packages directory: "
                      << packagesDirectory << '\n';
            return 1;
        }
        if (!copyPackage(source, destination)) {
            std::cerr << "vpm: package not found in registry: " << argv[2]
                      << '\n';
            return 1;
        }
        std::cout << "downloaded " << destination << '\n';
        return 0;
    }

    printUsage();
    return 2;
}
