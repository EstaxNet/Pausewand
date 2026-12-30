// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "store/store.hpp"

#include "core/path_text.hpp"

#include <windows.h>
#include <compressapi.h>

#include <cstring>
#include <fstream>
#include <iterator>

namespace xm {
namespace {

constexpr char kMagic[4] = {'P', 'W', 'F', 'S'};
constexpr std::uint32_t kVersion = 1;
constexpr std::uint8_t kStored = 0, kXpress = 1;

std::uint32_t fnv1a(std::string_view bytes)
{
    std::uint32_t hash = 2166136261u;
    for (const char c : bytes)
        hash = (hash ^ static_cast<std::uint8_t>(c)) * 16777619u;
    return hash;
}

template <class T>
void put(std::string& out, T value)
{
    out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

template <class T>
bool take(std::string_view& in, T& value)
{
    if (in.size() < sizeof(T))
        return false;
    std::memcpy(&value, in.data(), sizeof(T));
    in.remove_prefix(sizeof(T));
    return true;
}

// XPRESS Huffman, built into Windows (8 and later): kept only when it saves something.
std::optional<std::string> compress(std::string_view content)
{
    COMPRESSOR_HANDLE handle = nullptr;
    if (content.size() < 64 || !CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &handle))
        return std::nullopt;
    std::string out(content.size() + 1024, '\0');
    SIZE_T written = 0;
    const bool done = Compress(handle, content.data(), content.size(), out.data(), out.size(), &written);
    CloseCompressor(handle);
    if (!done || written >= content.size())
        return std::nullopt;
    out.resize(written);
    return out;
}

std::optional<std::string> decompress(std::string_view stored, std::uint32_t size)
{
    DECOMPRESSOR_HANDLE handle = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &handle))
        return std::nullopt;
    std::string out(size, '\0');
    SIZE_T written = 0;
    const bool done = Decompress(handle, stored.data(), stored.size(), out.data(), out.size(), &written);
    CloseDecompressor(handle);
    if (!done || written != size)
        return std::nullopt;
    return out;
}

} // namespace

bool Store::open(const std::filesystem::path& path, std::string& error)
{
    return load(path, error) == Opened::Whole;
}

bool Store::openKept(const std::filesystem::path& path, std::string& error)
{
    constexpr int kTries = 10;
    constexpr DWORD kBetweenTriesMs = 200;
    const auto beside = [&path](const wchar_t* suffix) { return std::filesystem::path(path) += suffix; };
    Opened opened = load(path, error);
    for (int i = 1; i < kTries && opened == Opened::Unreadable; ++i) {
        Sleep(kBetweenTriesMs);
        opened = load(path, error);
    }
    std::error_code failed; // no copy made: the store itself is whole
    if (opened == Opened::Whole) {
        error.clear();
        if (std::filesystem::exists(path, failed))
            std::filesystem::copy_file(path, beside(L".bak"), std::filesystem::copy_options::overwrite_existing, failed);
        return true;
    }
    std::string why;
    if (opened != Opened::Damaged || !std::filesystem::exists(beside(L".bak"), failed) || load(beside(L".bak"), why) != Opened::Whole)
        return false;
    // Copied, not moved: until the next save the damaged one stays there, and a game closed before that finds the copy again.
    if (!std::filesystem::copy_file(path, beside(L".damaged"), std::filesystem::copy_options::overwrite_existing, failed)) {
        const std::lock_guard guard(lock_);
        files_.clear(); // nothing loaded from a store that is not usable
        return false;
    }
    error += ": kept as .damaged, the copy made at the last start is used";
    const std::lock_guard guard(lock_);
    path_ = path;
    dirty_ = true;
    return true;
}

Store::Opened Store::load(const std::filesystem::path& path, std::string& error)
{
    const std::lock_guard guard(lock_);
    path_ = path;
    files_.clear();
    dirty_ = false;
    std::error_code refused; // not set for a file that is not there
    if (!std::filesystem::exists(path, refused)) {
        if (refused) // there maybe: taken for a new one, it would be written over
            error = "cannot be looked at: " + std::to_string(refused.value());
        return refused ? Opened::Unreadable : Opened::Whole;
    }
    std::ifstream file(path, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(file), {});
    if ((!file && !file.eof()) || bytes.size() != std::filesystem::file_size(path, refused)) {
        error = "cannot be read";
        return Opened::Unreadable;
    }
    if (bytes.size() < 16 || std::memcmp(bytes.data(), kMagic, 4) != 0) {
        error = "not a Pausewand store";
        return Opened::Damaged;
    }
    std::uint32_t check = 0;
    std::memcpy(&check, bytes.data() + bytes.size() - 4, 4);
    if (fnv1a(std::string_view(bytes).substr(0, bytes.size() - 4)) != check) {
        error = "damaged (checksum)";
        return Opened::Damaged;
    }
    std::string_view in(bytes.data() + 4, bytes.size() - 8);
    std::uint32_t version = 0, count = 0;
    if (!take(in, version) || version != kVersion || !take(in, count)) {
        error = "unknown version";
        return Opened::OtherVersion; // a later Pausewand's, maybe: never replaced
    }
    // Read apart, kept only whole: nothing of a damaged pak is loaded.
    std::map<std::string, Entry, std::less<>> loaded;
    if (std::string damaged = readEntries(in, count, loaded); !damaged.empty()) {
        error = std::move(damaged);
        return Opened::Damaged;
    }
    files_ = std::move(loaded);
    return Opened::Whole;
}

// The `count` entries after the header: each name, then its method, sizes and stored bytes, checked against what is left.
// "" on success, else what is damaged.
std::string Store::readEntries(std::string_view in, std::uint32_t count, std::map<std::string, Entry, std::less<>>& files)
{
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint16_t length = 0;
        Entry entry;
        std::uint32_t storedSize = 0;
        if (!take(in, length) || in.size() < length)
            return "damaged (names)";
        std::string name(in.substr(0, length));
        in.remove_prefix(length);
        if (!take(in, entry.method) || !take(in, entry.size) || !take(in, storedSize) || in.size() < storedSize ||
            entry.method > kXpress || entry.size > kMaxContent) // its size is allocated to decompress it
            return "damaged (" + name + ")";
        entry.stored.assign(in.substr(0, storedSize));
        in.remove_prefix(storedSize);
        files[std::move(name)] = std::move(entry);
    }
    return in.empty() ? "" : "damaged (bytes after the last file)";
}

std::optional<std::string> Store::read(std::string_view name) const
{
    const std::lock_guard guard(lock_);
    const auto found = files_.find(name);
    if (found == files_.end())
        return std::nullopt;
    const Entry& entry = found->second;
    return entry.method == kStored ? std::optional(entry.stored) : decompress(entry.stored, entry.size);
}

void Store::write(std::string name, std::string_view content)
{
    Entry entry;
    entry.size = static_cast<std::uint32_t>(content.size());
    if (auto packed = compress(content)) {
        entry.method = kXpress;
        entry.stored = std::move(*packed);
    } else {
        entry.stored.assign(content);
    }
    const std::lock_guard guard(lock_);
    if (const auto found = files_.find(name); found != files_.end() && found->second.size == entry.size &&
                                              found->second.stored == entry.stored)
        return; // unchanged: nothing to save
    files_[std::move(name)] = std::move(entry);
    dirty_ = true;
}

std::size_t Store::remove(std::string_view name)
{
    const std::lock_guard guard(lock_);
    std::size_t removed = 0;
    for (auto it = files_.begin(); it != files_.end();) {
        if (it->first == name || (name.ends_with('/') && it->first.starts_with(name))) {
            it = files_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    dirty_ |= removed > 0;
    return removed;
}

std::vector<std::string> Store::list(std::string_view prefix) const
{
    const std::lock_guard guard(lock_);
    std::vector<std::string> names;
    for (const auto& [name, entry] : files_)
        if (name.starts_with(prefix))
            names.push_back(name);
    return names;
}

bool Store::dirty() const
{
    const std::lock_guard guard(lock_);
    return dirty_;
}

bool Store::save(std::string& error)
{
    std::string bytes(kMagic, 4);
    {
        const std::lock_guard guard(lock_);
        put(bytes, kVersion);
        put(bytes, static_cast<std::uint32_t>(files_.size()));
        for (const auto& [name, entry] : files_) {
            if (name.size() > 0xFFFF || entry.stored.size() > kMaxContent || entry.size > kMaxContent) {
                // Cut short, they would make a pak that no longer opens: nothing saved instead.
                error = "too long to keep: " + name.substr(0, 80);
                return false;
            }
            put(bytes, static_cast<std::uint16_t>(name.size()));
            bytes += name;
            put(bytes, entry.method);
            put(bytes, entry.size);
            put(bytes, static_cast<std::uint32_t>(entry.stored.size()));
            bytes += entry.stored;
        }
        dirty_ = false;
    }
    put(bytes, fnv1a(bytes));
    std::filesystem::path temporary = path_;
    temporary += L".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file.write(bytes.data(), static_cast<std::streamsize>(bytes.size())) || !file.flush()) {
            error = "cannot write " + utf8(temporary);
            const std::lock_guard guard(lock_);
            dirty_ = true;
            return false;
        }
    }
    // On the disk before it takes the good file's place: after a power cut, a renamed file may hold nothing yet. Not
    // possible (a network drive that cannot): saved as well as it can be.
    if (const HANDLE written = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr); written != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(written);
        CloseHandle(written);
    }
    if (!MoveFileExW(temporary.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot replace " + utf8(path_) + " (error " + std::to_string(GetLastError()) + ")";
        const std::lock_guard guard(lock_);
        dirty_ = true;
        return false;
    }
    return true;
}

} // namespace xm
