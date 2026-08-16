// file_creator.cpp
//
// The last stage of unpacking: given the parsed [path, offset, size] file
// metadata and the still-open archive FILE*, recreates every file's parent
// directories and streams its bytes back out of the archive onto disk.

#include <iostream>
#include <fstream>
#include <filesystem>
#include <vector>
#include <cstdio>
#include <cstring>

#include "headers/zaf_types.h" // Shared SplitFilesResult definition (see that header for why).

namespace fs = std::filesystem;

extern "C"
{
    // extract_segments_from_stream
    // -----------------------------
    // `f` is the already-open archive file, positioned (per `start_cursor`)
    // at the {0x80, 0x81, 0xAF} marker that terminates the file-metadata
    // section and introduces the raw file-data section.
    //
    // `split_data.group1[i]` / `group3[i]` give the i-th file's relative
    // path and byte size respectively. group2 (byte offsets) is currently
    // unused here: files are read back in the exact same order they were
    // written by write_documents() in main.c, so a simple sequential
    // fread/fwrite stream is sufficient and doesn't need per-file seeking.
    // (If extraction is ever parallelized or made random-access, group2 is
    // there to make per-file seeking possible - just remember it's an
    // offset from the start of the data section, i.e. from the first byte
    // right after this 3-byte marker.)
    int extract_segments_from_stream(SplitFilesResult split_data, FILE *f, long start_cursor)
    {
        if (f == nullptr || split_data.group1 == nullptr || split_data.group3 == nullptr)
        {
            std::cerr << " Invalid file stream or structure pointers.\n";
            return 0;
        }

        // Move to the start of the {0x80, 0x81, 0xAF} marker...
        if (fseek(f, start_cursor, SEEK_SET) != 0)
        {
            std::perror("Failed aligning stream cursor position");
            return 0;
        }

        // ...then consume and verify the marker itself. `start_cursor` (as
        // produced by get_next_segment() in main.c) points at the START of
        // the marker, not past it - the marker bytes still need to be
        // skipped before the actual file data begins. Previously this step
        // was missing entirely, so extraction began reading 3 bytes early:
        // the first "file" silently absorbed the marker bytes as its own
        // leading data, every file after that was shifted out of alignment
        // by those same 3 bytes, and the very last file ran out of stream
        // 3 bytes short - corrupting every extracted file in the archive.
        unsigned char marker[3];
        size_t marker_read = fread(marker, 1, 3, f);
        const unsigned char expected_marker[3] = {0x80, 0x81, 0xAF};
        if (marker_read != 3 || memcmp(marker, expected_marker, 3) != 0)
        {
            std::cerr << " File-data marker {0x80, 0x81, 0xAF} not found at offset "
                       << start_cursor << " - archive is malformed or truncated.\n";
            return 0;
        }

        int processed_files = 0;
        size_t loops = split_data.size1; // Runs for every entry in the first array.

        for (size_t i = 0; i < loops; ++i)
        {
            // Check for safe mapping boundaries across the independent arrays.
            if (split_data.group1[i] == nullptr || i >= split_data.size3 || split_data.group3[i] == nullptr)
            {
                std::cerr << " Skipping entry at index " << i << " due to missing bounds data.\n";
                continue;
            }

            // 1. Establish the output file path destination.
            fs::path target_file_path(split_data.group1[i]);

            // Generate the parent folders if they don't already exist on disk.
            if (target_file_path.has_parent_path())
            {
                try
                {
                    fs::create_directories(target_file_path.parent_path());
                }
                catch (const fs::filesystem_error &e)
                {
                    std::cerr << " Failed creating folders for: " << target_file_path << " -> " << e.what() << "\n";
                    continue;
                }
            }

            // 2. Parse the target byte-count from the third array string segment.
            long long bytes_to_write = 0;
            try
            {
                bytes_to_write = std::stoll(split_data.group3[i]);
            }
            catch (const std::exception &e)
            {
                std::cerr << " Skipping entry " << i << ". Invalid numeric string size: " << split_data.group3[i] << "\n";
                continue;
            }

            if (bytes_to_write < 0)
            {
                std::cerr << " Negative byte parameter specified at index " << i << ". Skipping.\n";
                continue;
            }

            // 3. Open the output target file stream in binary mode.
            std::ofstream output_file(target_file_path, std::ios::out | std::ios::binary);
            if (!output_file.is_open())
            {
                std::cerr << " Could not create target file: " << target_file_path << "\n";
                continue;
            }

            // 4. Sequential streaming block: read from source 'f' and write out to 'output_file'.
            std::vector<char> buffer(4096); // 4KB stream buffer chunk.
            long long remaining_bytes = bytes_to_write;
            bool stream_error = false;

            while (remaining_bytes > 0)
            {
                size_t chunk_size = (remaining_bytes > 4096) ? 4096 : static_cast<size_t>(remaining_bytes);

                // Read directly from the standard C library file pointer stream context.
                size_t bytes_read = std::fread(buffer.data(), 1, chunk_size, f);

                if (bytes_read == 0)
                {
                    if (std::feof(f))
                    {
                        std::cerr << " Reached unexpected End of File while extracting " << target_file_path << ".\n";
                    }
                    else
                    {
                        std::perror(" Stream corruption reading binary asset block");
                    }
                    stream_error = true;
                    break;
                }

                // Push the data blocks to our target binary file output.
                output_file.write(buffer.data(), bytes_read);
                if (!output_file)
                {
                    std::cerr << " Disk write fault on file: " << target_file_path << "\n";
                    stream_error = true;
                    break;
                }

                remaining_bytes -= bytes_read;
            }

            output_file.close();

            if (!stream_error)
            {
                std::cout << " Written " << bytes_to_write << " bytes safely into -> " << target_file_path << "\n";
                processed_files++;
            }
        }

        return processed_files;
    }
}
