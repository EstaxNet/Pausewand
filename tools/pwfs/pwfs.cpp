// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// pwfs: installs files into Pausewand.pak, the compressed store next to the ASI, and takes them out.
//
//   pwfs list    <Pausewand.pak> [prefix]                 what it holds, with sizes
//   pwfs add     <Pausewand.pak> <folder in pak> <file or folder>...
//                                                          a folder is added with what it holds ("modules" + fonts\ gives
//                                                          modules/fonts/...)
//   pwfs remove  <Pausewand.pak> <name, or folder/>...
//   pwfs extract <Pausewand.pak> <output folder> [prefix]
//
// Exit code 0 on success, 1 on an error (said on stderr), 2 on bad arguments.

#include "store/store.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int fail(const std::string& text)
{
    std::fprintf(stderr, "pwfs: %s\n", text.c_str());
    return 1;
}

std::filesystem::path fromUtf8(std::string_view text)
{
    return std::u8string(text.begin(), text.end());
}

std::string utf8(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

bool openStore(xm::Store& store, const char* path)
{
    std::string error;
    if (store.open(fromUtf8(path), error))
        return true;
    fail(std::string(path) + ": " + error);
    return false;
}

bool saveStore(xm::Store& store)
{
    std::string error;
    if (store.save(error))
        return true;
    fail(error);
    return false;
}

// "modules" + "a/b.dll": "modules/a/b.dll", whatever slashes the user typed.
std::string join(std::string folder, const std::filesystem::path& relative)
{
    for (char& c : folder)
        if (c == '\\')
            c = '/';
    while (!folder.empty() && folder.back() == '/')
        folder.pop_back();
    const std::u8string generic = relative.generic_u8string();
    const std::string name(generic.begin(), generic.end());
    return folder.empty() ? name : folder + "/" + name;
}

int add(xm::Store& store, const std::string& folder, const std::vector<std::filesystem::path>& sources)
{
    int added = 0;
    const auto addFile = [&](const std::filesystem::path& file, const std::filesystem::path& relative) {
        std::ifstream stream(file, std::ios::binary);
        const std::string content(std::istreambuf_iterator<char>(stream), {});
        if (!stream && !stream.eof())
            return false;
        store.write(join(folder, relative), content);
        std::printf("added %s (%zu bytes)\n", join(folder, relative).c_str(), content.size());
        ++added;
        return true;
    };
    for (const auto& given : sources) {
        // "fonts\\" or ".": the folder's own name all the same ("fonts", the current folder's).
        const std::filesystem::path source = std::filesystem::absolute(given).lexically_normal();
        const std::filesystem::path named = source.has_filename() ? source : source.parent_path();
        std::error_code error;
        if (std::filesystem::is_directory(named, error)) {
            std::filesystem::recursive_directory_iterator walk(named, error), end;
            for (; !error && walk != end; walk.increment(error)) {
                const bool file = walk->is_regular_file(error);
                if (!error && file && !addFile(walk->path(), named.filename() / std::filesystem::relative(walk->path(), named)))
                    return fail("cannot read " + utf8(walk->path()));
            }
            if (error) // a folder that cannot be read: said, not skipped
                return fail("cannot list " + utf8(named) + ": " + error.message());
        } else if (!addFile(named, named.filename())) {
            return fail("cannot read " + utf8(given));
        }
    }
    return added > 0 ? 0 : fail("nothing to add");
}

// Writes the files whose name starts with `prefix` under `out`, at their path in the pak. 0, or 1 at the first failure.
int extract(const xm::Store& store, const std::filesystem::path& out, const std::string& prefix)
{
    for (const std::string& name : store.list(prefix)) {
        // A pak from someone else may name "../x.dll" or "C:/x.dll": nothing is written outside the output folder.
        const std::filesystem::path relative = fromUtf8(name);
        if (relative.has_root_name() || relative.has_root_directory() || std::ranges::any_of(relative, [](const std::filesystem::path& part) { return part == L".."; }))
            return fail("refused, outside the output folder: " + name);
        const std::filesystem::path target = out / relative;
        std::error_code ignored;
        std::filesystem::create_directories(target.parent_path(), ignored);
        const auto content = store.read(name);
        std::ofstream file(target, std::ios::binary);
        if (content)
            file.write(content->data(), static_cast<std::streamsize>(content->size()));
        file.close(); // what fails at the last flush (a full disk) is seen here
        if (!content || file.fail())
            return fail("cannot extract " + name);
        std::printf("extracted %s\n", name.c_str());
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const std::string command = argc > 2 ? argv[1] : "";
    xm::Store store;
    if (command == "list") {
        if (!openStore(store, argv[2]))
            return 1;
        for (const std::string& name : store.list(argc > 3 ? argv[3] : ""))
            std::printf("%-56s %10zu\n", name.c_str(), store.read(name).value_or("").size());
        return 0;
    }
    if (command == "add" && argc > 4) {
        if (!openStore(store, argv[2]))
            return 1;
        std::vector<std::filesystem::path> sources;
        for (int i = 4; i < argc; ++i)
            sources.push_back(fromUtf8(argv[i]));
        const int result = add(store, argv[3], sources);
        return result == 0 && saveStore(store) ? 0 : 1;
    }
    if (command == "remove" && argc > 3) {
        if (!openStore(store, argv[2]))
            return 1;
        std::size_t removed = 0;
        for (int i = 3; i < argc; ++i)
            removed += store.remove(argv[i]);
        std::printf("removed %zu file(s)\n", removed);
        return removed > 0 && saveStore(store) ? 0 : 1;
    }
    if (command == "extract" && argc > 3) {
        if (!openStore(store, argv[2]))
            return 1;
        return extract(store, fromUtf8(argv[3]), argc > 4 ? argv[4] : "");
    }
    std::fprintf(stderr, "pwfs list <pak> [prefix] | add <pak> <folder in pak> <file or folder>... | remove <pak> <name or folder/>... | "
                         "extract <pak> <output folder> [prefix]\n");
    return 2;
}
