// create_directories.cpp
//
// Small C++ helper, exposed to the C side of ZAF, that recreates a batch of
// directory paths on disk during unpacking. std::filesystem::create_directories
// already creates any missing intermediate parent directories for us, so the
// caller doesn't need to sort the paths or create them in a particular order.

#include <iostream>
#include <filesystem>

namespace fs = std::filesystem;

// extern "C" prevents C++ name-mangling so the C side (main.c) can call this
// function by its plain symbol name.
extern "C"
{

    // Recreates every directory path in `paths` (an array of `count` C
    // strings). Returns how many of them ended up existing on disk
    // (freshly created or already present) so the caller can sanity-check
    // that nothing silently failed.
    int create_directories_from_c(const char **paths, size_t count)
    {
        if (paths == nullptr || count == 0)
        {
            return 0; // Nothing to do.
        }

        int success_count = 0;

        for (size_t i = 0; i < count; ++i)
        {
            // Guard against null or empty entries - an empty path here used
            // to be the normal case before the relative-path bug (see
            // directory_structure.cpp) was fixed. Keeping the guard is cheap
            // insurance against any future regression that reintroduces it.
            if (paths[i] == nullptr || paths[i][0] == '\0')
                continue;

            try
            {
                // std::filesystem handles cross-platform path conversions
                // (and creates any missing parent directories) automatically.
                if (fs::create_directories(paths[i]))
                {
                    std::cout << " Created: " << paths[i] << std::endl;
                    success_count++;
                }
                else
                {
                    std::cout << " Already exists: " << paths[i] << std::endl;
                    success_count++; // Counted as success since the path is validly usable.
                }
            }
            catch (const fs::filesystem_error &e)
            {
                std::cerr << " Failed creating " << paths[i] << ": " << e.what() << std::endl;
            }
        }

        return success_count;
    }
}
