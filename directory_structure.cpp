// directory_structure.cpp
//
// Walks a source directory tree and produces the two metadata sections that
// go into a .zaf archive:
//
//   1. printDirectoryStructure() - the list of every SUBDIRECTORY (not the
//      files) under the target folder, used on unpack to recreate the empty
//      folder skeleton before any file bytes are written.
//
//   2. printFiles() - a flat [path, offset, size, path, offset, size, ...]
//      list describing every regular FILE under the target folder, used on
//      unpack to know what to create and how many bytes belong to each one.
//
// Both entry points also stream their text straight into the open archive
// FILE* as they go (via Print_to_file, defined in main.c), and return the
// same data back to the caller as a C string array so main.c can reuse it
// immediately afterwards (e.g. to stream the actual file bytes).

#include <iostream>
#include <filesystem>
#include <vector>
#include <string>
#include <cstring>
#include <cstdlib>
#include <cstdio> // std::fopen, std::fclose, FILE*

namespace fs = std::filesystem;

extern "C" {
    void Print_to_file(const char* text, FILE *f);
    long int read_file_size(FILE* file);
}

// ---------------------------------------------------------------------------
// Path helper
// ---------------------------------------------------------------------------
//
// Every entry we record needs to be relative to the archive's root, but with
// the root folder's own name kept as the first path component (e.g. packing
// "testsrc" should produce entries like "testsrc/sub1/file.txt", not just
// "sub1/file.txt"), so that unpacking reproduces the same top-level folder
// name automatically.
//
// The original approach was `fs::relative(entry, basePath.parent_path())`.
// That breaks whenever basePath is a bare, single-component name (e.g. the
// user just runs `zaf pack testsrc archive`, which is the common case):
// basePath.parent_path() is then an EMPTY path, and
// std::filesystem::relative(p, base) is specified to return an empty path
// whenever `p` and `base` don't have compatible roots after being resolved -
// which is exactly what happens when `base` is empty. The result: every
// single path written to the archive silently became "" (an empty string),
// which is the actual source of the "corrupted files and directories" bug -
// directories never got created, file names collided into nothing, and
// write_documents() in main.c ended up trying to fopen("") for every file.
//
// The fix: always resolve basePath to an ABSOLUTE path first before taking
// its parent. An absolute path always has a real, non-empty parent (at worst
// the filesystem root), so fs::relative() has a valid anchor to work from
// regardless of whether the user passed a bare name, a relative path with
// subdirectories, or an absolute path.
static fs::path computeRelativeAnchor(const fs::path& basePath) {
    return fs::absolute(basePath).parent_path();
}

// If the caller passes a directory path with a trailing separator (e.g.
// "testsrc/" instead of "testsrc" - an easy thing to do with shell tab
// completion), std::filesystem treats the path as ending in an empty final
// component: filename() becomes "", and - critically -
// fs::absolute(...).parent_path() then resolves to the target directory
// ITSELF rather than its parent. That silently drops the target folder's
// own name from every relative path computed below, which breaks the
// assumption (relied on elsewhere) that packed paths are openable relative
// to the current working directory. Stripping trailing separators up front
// keeps "testsrc" and "testsrc/" behaving identically.
static fs::path stripTrailingSeparators(const fs::path& p) {
    std::string s = p.string();
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) {
        s.pop_back();
    }
    return fs::path(s);
}

// Recursive worker function that scans directories and records every
// SUBDIRECTORY it finds (regular files are ignored here; see runFileScan).
static void runDirectoryScan(const fs::path& basePath, const fs::path& relativeAnchor,
                              const fs::path& currentPath, std::vector<std::string>& path_vector, FILE *f) {
    try {
        if (fs::exists(currentPath) && fs::is_directory(currentPath)) {
            for (const auto& entry : fs::directory_iterator(currentPath)) {

                std::string filename = entry.path().filename().string();
                if (filename.find("Zone.Identifier") != std::string::npos) {
                    continue; // Windows NTFS alternate-data-stream artifact; never real content.
                }

                // Don't follow symlinks: a symlink that (directly or via a
                // longer cycle) points back at an ancestor directory would
                // otherwise make this recursion loop forever.
                if (fs::is_symlink(entry.symlink_status())) {
                    continue;
                }

                if (fs::is_directory(entry.status())) {
                    std::string exact_relative_path = fs::relative(entry.path(), relativeAnchor).string();

                    if (f) {
                        Print_to_file(exact_relative_path.c_str(), f);
                    } else {
                        std::cout << "could not print to file\n";
                    }

                    path_vector.push_back(exact_relative_path);
                    runDirectoryScan(basePath, relativeAnchor, entry.path(), path_vector, f);
                }
            }
        }
    } catch (const fs::filesystem_error& e) {
        std::cerr << "Error accessing path: " << e.what() << "\n";
    }
}

// Recursive worker function that walks FILES and, for each one, appends
// three separate vector entries: its relative path, its byte offset within
// the archive's data section, and its size in bytes.
//
// `current_offset` is threaded through by reference (rather than the
// original `static long long`, which made the function non-reentrant and
// relied on a fragile "reset when currentPath == basePath" check). The
// caller now owns the counter and seeds it once before the top-level call.
static void runFileScan(const fs::path& basePath, const fs::path& relativeAnchor,
                         const fs::path& currentPath, std::vector<std::string>& path_vector,
                         FILE *f, long long& current_offset) {
    try {
        if (fs::exists(currentPath) && fs::is_directory(currentPath)) {
            for (const auto& entry : fs::directory_iterator(currentPath)) {
                std::string filename = entry.path().filename().string();
                if (filename.find("Zone.Identifier") != std::string::npos) {
                    continue;
                }

                if (fs::is_symlink(entry.symlink_status())) {
                    continue; // Skip symlinks - avoids cycles and dangling-target read failures.
                }

                if (fs::is_directory(entry.status())) {
                    runFileScan(basePath, relativeAnchor, entry.path(), path_vector, f, current_offset);
                }
                else if (fs::is_regular_file(entry.status())) {
                    std::string exact_relative_path = fs::relative(entry.path(), relativeAnchor).string();

                    long file_size = 0;
                    FILE *target_file = std::fopen(entry.path().string().c_str(), "rb");
                    if (target_file) {
                        file_size = read_file_size(target_file);
                        std::fclose(target_file);
                    } else {
                        std::cerr << "Warning: could not open '" << entry.path().string()
                                   << "' to measure its size; recording size 0.\n";
                    }

                    long long item_offset = current_offset;
                    current_offset += file_size;

                    if (f) {
                        // Writes, each null-terminated in turn: path, offset, size.
                        Print_to_file(exact_relative_path.c_str(), f);

                        std::string offset_str = std::to_string(item_offset);
                        Print_to_file(offset_str.c_str(), f);

                        std::string size_str = std::to_string(file_size);
                        Print_to_file(size_str.c_str(), f);
                    } else {
                        std::cout << "could not print to file\n";
                    }

                    // Push the same three fields into the vector, in the
                    // same order, so the caller (main.c) can reuse them
                    // directly to stream the file's bytes right after.
                    path_vector.push_back(exact_relative_path);
                    path_vector.push_back(std::to_string(item_offset));
                    path_vector.push_back(std::to_string(file_size));
                }
            }
        }
    } catch (const fs::filesystem_error& e) {
        std::cerr << "Error accessing path: " << e.what() << "\n";
    }
}

extern "C" {

    char** printDirectoryStructure(const char* dirPath, FILE *f, int* out_count) {
        if (!out_count) return nullptr;
        *out_count = 0;
        if (!dirPath) return nullptr;

        std::vector<std::string> path_vector;
        fs::path targetPath = stripTrailingSeparators(fs::path(dirPath));
        fs::path relativeAnchor = computeRelativeAnchor(targetPath);

        runDirectoryScan(targetPath, relativeAnchor, targetPath, path_vector, f);

        if (path_vector.empty()) return nullptr;

        *out_count = static_cast<int>(path_vector.size());
        char** c_array = static_cast<char**>(std::malloc(sizeof(char*) * (*out_count)));
        if (!c_array) {
            *out_count = 0;
            return nullptr;
        }

        for (int i = 0; i < *out_count; ++i) {
            size_t str_len = path_vector[i].length();
            c_array[i] = static_cast<char*>(std::malloc(str_len + 1));
            if (c_array[i]) {
                std::strcpy(c_array[i], path_vector[i].c_str());
            } else {
                c_array[i] = nullptr;
            }
        }

        return c_array;
    }

    char** printFiles(const char* dirPath, FILE *f, int* out_count) {
        if (!out_count) return nullptr;
        *out_count = 0;
        if (!dirPath) return nullptr;

        std::vector<std::string> path_vector;
        fs::path targetPath = stripTrailingSeparators(fs::path(dirPath));
        fs::path relativeAnchor = computeRelativeAnchor(targetPath);
        long long current_offset = 0; // Byte offset within the archive's file-data section.

        runFileScan(targetPath, relativeAnchor, targetPath, path_vector, f, current_offset);

        if (path_vector.empty()) return nullptr;

        // Total count is 3 * number of files (path, offset, size per file).
        *out_count = static_cast<int>(path_vector.size());
        char** c_array = static_cast<char**>(std::malloc(sizeof(char*) * (*out_count)));
        if (!c_array) {
            *out_count = 0;
            return nullptr;
        }

        for (int i = 0; i < *out_count; ++i) {
            size_t str_len = path_vector[i].length();
            c_array[i] = static_cast<char*>(std::malloc(str_len + 1));
            if (c_array[i]) {
                std::strcpy(c_array[i], path_vector[i].c_str());
            } else {
                c_array[i] = nullptr;
            }
        }

        return c_array;
    }

    void freeDirectoryStructure(char** paths_array, int count) {
        if (!paths_array) return;
        for (int i = 0; i < count; ++i) {
            if (paths_array[i]) {
                std::free(paths_array[i]);
            }
        }
        std::free(paths_array);
    }

    void freeFiles(char** paths_array, int count) {
        if (!paths_array) return;
        for (int i = 0; i < count; ++i) {
            if (paths_array[i]) {
                std::free(paths_array[i]);
            }
        }
        std::free(paths_array);
    }
}
