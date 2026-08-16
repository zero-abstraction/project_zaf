// main.c
//
// ZAF ("Zero Abstraction File") container format: packs a directory tree
// into a single .zaf file and unpacks a .zaf file back into a directory
// tree. This file owns the on-disk format itself (header, section markers,
// metadata parsing) and the CLI entry point; the actual directory walking,
// directory creation, and file-data extraction live in the small C++
// helpers (directory_structure.cpp, create_directories.cpp,
// file_creator.cpp) that this file calls into via extern "C".
//
// On-disk layout (all multi-byte fields are raw bytes, not integers,
// unless noted):
//
//   [0..5]   6-byte header: 0x5A 0x41 0x46 0x11 <version major> <version minor>
//   [6..]    Directory list: NUL-separated relative directory paths
//   ...      3-byte marker: 0xFF 0xFE 0xFD  (end of directory list)
//   ...      File metadata: NUL-separated triples of
//              (relative path, byte offset within the data section, byte size)
//   ...      3-byte marker: 0x80 0x81 0xAF  (end of file metadata / start of data)
//   ...      Raw file bytes, one file after another, in the same order
//            they appear in the file metadata section.
//
// _POSIX_C_SOURCE must be defined before any standard header is included -
// it's what makes <string.h> declare strdup(). Without it, under a strict
// C standard (e.g. -std=c11 without GNU extensions), strdup() has no
// visible prototype; the compiler then assumes it returns `int`, and the
// returned pointer gets silently truncated to 32 bits on any 64-bit
// platform. That's a real, if intermittent, memory-corruption bug - it
// happened to work in earlier testing only because the default compiler
// mode papered over it with a warning instead of failing.
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#include "headers/version.h"
#include "headers/zaf_types.h" // Shared SplitFilesResult definition - keep in sync with file_creator.cpp via this header, not a second typedef.

// Functions implemented in the C++ helper files, exposed here via extern "C".
char **printDirectoryStructure(const char *dirPath, FILE *f, int *out_count);
char **printFiles(const char *dirPath, FILE *f, int *out_count);
void freeDirectoryStructure(char **paths_array, int count);
void freeFiles(char **paths_array, int count);
int create_directories_from_c(const char **paths, size_t count);
int extract_segments_from_stream(SplitFilesResult split_data, FILE *f, long start_cursor);

void Print_to_file(const char *text, FILE *f)
{
    // Writes `text` followed by a single NUL byte. The NUL acts as a
    // delimiter so that multiple strings written back-to-back can be told
    // apart again when the file is read back in.
    fwrite(text, 1, strlen(text), f);
    unsigned char null_byte = 0x00;
    fwrite(&null_byte, 1, 1, f);
}

bool write_document_bytes(FILE *source, FILE *dest, size_t buffer_size)
{
    // Streams the entirety of `source` into `dest`, `buffer_size` bytes at
    // a time. Returns true on success, false if a read error (not EOF)
    // occurred partway through.
    //
    // The buffer is now allocated once, outside the loop (the original
    // version malloc'd/freed a fresh buffer on every single chunk, which
    // is wasted work for large files) and its allocation is checked, since
    // an unchecked malloc failure would previously have caused a NULL
    // pointer to be handed straight to fread/fwrite.
    unsigned char *buffer = malloc(buffer_size);
    if (buffer == NULL)
    {
        fprintf(stderr, "Error: out of memory allocating a %zu-byte copy buffer\n", buffer_size);
        return false;
    }

    bool ok = true;
    while (1)
    {
        size_t bytes_read = fread(buffer, 1, buffer_size, source);
        if (bytes_read > 0)
        {
            fwrite(buffer, 1, bytes_read, dest);
        }
        if (bytes_read < buffer_size)
        {
            if (ferror(source))
            {
                fprintf(stderr, "Error: read failure while streaming file contents\n");
                ok = false;
            }
            break; // Reached EOF (the normal case) or hit an error - either way, stop.
        }
    }

    free(buffer);
    return ok;
}

bool write_document_bytes_from_path(const char *source_path, FILE *dest)
{
    // Opens `source_path` and streams its bytes into `dest`. Returns false
    // (instead of the original code, which just printed an error and
    // silently moved on) so the caller can tell that fewer bytes were
    // written than the metadata section promised - continuing silently
    // here is exactly what produces a desynchronised, corrupted archive,
    // because every file packed after a failed one would then be read back
    // at the wrong offset during unpacking.
    FILE *source = fopen(source_path, "rb");
    if (source == NULL)
    {
        fprintf(stderr, "Error opening source file: %s\n", source_path);
        return false;
    }
    bool ok = write_document_bytes(source, dest, BUFFER_SIZE_FOR_READING);
    fclose(source);
    return ok;
}

int write_documents(const char **source_paths, int count, FILE *dest)
{
    // Writes the raw bytes of every file referenced in `source_paths`
    // (a flat [path, offset, size, path, offset, size, ...] array - only
    // every 3rd entry, starting at index 0, is an actual path) into `dest`,
    // in order. Returns the number of files that FAILED to write correctly,
    // so the caller can warn the user if the resulting archive is unreliable.
    int failures = 0;
    for (int i = 0; i < count; i += 3)
    {
        if (!write_document_bytes_from_path(source_paths[i], dest))
        {
            failures++;
        }
    }
    return failures;
}

char **write_metadata1_to_file(const char *dirPath, FILE *f, int *path_copy_count)
{
    // Writes the directory-list metadata section and returns the paths that
    // were written, so the caller retains ownership and can free them once
    // it's done (freeing them here would hand the caller a dangling
    // pointer).
    int path_count;
    char **paths = printDirectoryStructure(dirPath, f, &path_count);

    *path_copy_count = path_count;
    return paths;
}

char **write_metadata2_to_file(const char *dirPath, FILE *f, int *path_copy_count)
{
    // Writes the file-metadata section (path/offset/size triples) and
    // returns the same flat array, for the same reason as above - the
    // caller needs it again immediately afterwards to stream the actual
    // file bytes via write_documents().
    int path_count;
    char **paths = printFiles(dirPath, f, &path_count);

    *path_copy_count = path_count;
    return paths;
}

void initial_magic_number_writer(FILE *f)
{
    // Writes the 6-byte file header: a 4-byte magic number identifying the
    // ZAF format, followed by 1 major + 1 minor version byte.
    unsigned char bytes[] = {0x5A, 0x41, 0x46, 0x11, VERSION_NUMBER_BYTES_MAJOR, VERSION_NUMBER_BYTES_MINOR};
    fwrite(bytes, 1, sizeof(bytes), f);
}

void incompatible_hex_byte_writer_for_directories(FILE *f)
{
    // Writes the 3-byte marker {0xFF, 0xFE, 0xFD} that ends the directory
    // list. These bytes were chosen because they're not valid UTF-8 and
    // won't naturally occur inside a NUL-terminated path string, making
    // them safe to scan for as a section boundary.
    unsigned char bytes[] = {0xFF, 0xFE, 0xFD};
    fwrite(bytes, 1, sizeof(bytes), f);
}

void incompatible_hex_byte_writer_for_files(FILE *f)
{
    // Writes the 3-byte marker {0x80, 0x81, 0xAF} that ends the file
    // metadata section and introduces the raw file-data section.
    unsigned char bytes[] = {0x80, 0x81, 0xAF};
    fwrite(bytes, 1, sizeof(bytes), f);
}

long int read_file_size(FILE *file)
{
    // Returns the size, in bytes, of the still-open file `file`, leaving
    // its read position unchanged afterwards.
    long int current_position = ftell(file);
    fseek(file, 0, SEEK_END);
    long int size = ftell(file);
    fseek(file, current_position, SEEK_SET);
    return size;
}

int read_magic_bytes(FILE *f)
{
    // Reads the first 6 bytes of `f` and checks that they match the
    // expected ZAF header (magic number + version). Returns 1 if they
    // match, 0 otherwise. On success, the file's read position ends up
    // right after the header (offset 6) - which is exactly where the
    // directory-list section begins.
    //
    // The original version of this function had a `for` loop around a
    // single unconditional `return`, so it only ever compared once no
    // matter the loop bound - functionally harmless (a 6-byte memcmp is a
    // 6-byte memcmp either way) but confusing and dead code, so it's been
    // simplified to what it was actually doing.
    if (f == NULL)
    {
        fprintf(stderr, "read_magic_bytes: file pointer is NULL\n");
        return 0;
    }

    unsigned char expected_bytes[6] = {0x5A, 0x41, 0x46, 0x11, VERSION_NUMBER_BYTES_MAJOR, VERSION_NUMBER_BYTES_MINOR};
    unsigned char buffer[6];

    size_t bytes_read = fread(buffer, 1, 6, f);
    if (bytes_read < 6)
    {
        fprintf(stderr, "read_magic_bytes: could not read a full 6-byte header (archive is too short)\n");
        return 0;
    }

    if (memcmp(expected_bytes, buffer, sizeof(expected_bytes)) == 0)
    {
        return 1;
    }

    fprintf(stderr, "read_magic_bytes: header does not match the expected ZAF magic number/version\n");
    return 0;
}
unsigned char *get_directory_list(FILE *f, long *cursor_count, size_t *output_size)
{
    // Reads everything between the end of the 6-byte header and the first
    // {0xFF, 0xFE, 0xFD} marker - i.e. the raw directory-list section - into
    // a heap buffer, and reports (via `cursor_count`) the file offset where
    // that marker begins, so the caller knows where to resume reading.

    // Safety check for all required pointer arguments.
    if (f == NULL || cursor_count == NULL || output_size == NULL)
    {
        fprintf(stderr, "Invalid arguments provided to get_directory_list\n");
        return NULL;
    }

    // Clear output parameters early in case of error exits.
    *cursor_count = -1;
    *output_size = 0;

    // Move past the 6-byte header (4-byte magic number + 1 major + 1 minor
    // version byte). This used to seek to offset 7 - one byte too far - so
    // every archive silently lost the first byte of its directory-list
    // section on every single unpack. For a top-level directory whose name
    // was already being resolved as an empty string (see the
    // directory_structure.cpp fix), this compounded with that bug to
    // produce badly corrupted output; even once that other bug is fixed,
    // this off-by-one alone was enough to truncate/corrupt the very first
    // directory name in every archive.
    if (fseek(f, 6, SEEK_SET) != 0)
    {
        perror("Initial fseek failed");
        return NULL;
    }

    const unsigned char target[3] = {0xFF, 0xFE, 0xFD};
    size_t capacity = 16; // Use a power of 2 for optimal heap alignment.
    size_t size = 0;

    unsigned char *buffer = malloc(capacity * sizeof(unsigned char));
    if (!buffer)
    {
        perror("Initial allocation failed");
        return NULL;
    }

    int byte;
    bool found = false;

    while ((byte = fgetc(f)) != EOF)
    {
        // Dynamic array resizing.
        if (size >= capacity)
        {
            size_t new_capacity = capacity * 2;
            unsigned char *temp = realloc(buffer, new_capacity * sizeof(unsigned char));
            if (!temp)
            {
                perror("Reallocation failed");
                free(buffer);
                return NULL;
            }
            buffer = temp;
            capacity = new_capacity;
        }

        // Append the current byte.
        buffer[size] = (unsigned char)byte;
        size++;

        // Track and check the 3-byte delimiter sequence.
        if (size >= 3)
        {
            if (buffer[size - 3] == target[0] &&
                buffer[size - 2] == target[1] &&
                buffer[size - 1] == target[2])
            {
                found = true;
                break;
            }
        }
    }

    if (found)
    {
        // 1. STRIP THE MARKER: Remove the 3 delimiter bytes from the data count.
        size_t data_size = size - 3;

        // 2. ADJUST CURSOR: Set file position to point right BEFORE the marker.
        if (fseek(f, -3, SEEK_CUR) == 0)
        {
            *cursor_count = ftell(f);
        }
        else
        {
            // Fallback strategy if relative fseek fails on certain streams.
            *cursor_count = ftell(f) - 3;
        }

        // 3. SHRINK TO FIT: Reallocate buffer down to actual data size to save memory.
        if (data_size > 0)
        {
            unsigned char *shrunk_buffer = realloc(buffer, data_size * sizeof(unsigned char));
            if (shrunk_buffer)
            {
                buffer = shrunk_buffer;
            }
        }
        else
        {
            // Marker was found immediately at the beginning; buffer is empty.
            free(buffer);
            buffer = NULL;
        }

        // 4. RETURN SIZE: Inform caller of the exact payload length.
        *output_size = data_size;
        return buffer;
    }
    else
    {
        fprintf(stderr, "Sequence delimiter not found before End of File.\n");
        free(buffer);
        return NULL;
    }
}

unsigned char *get_next_segment(FILE *f, long *cursor_count, size_t *output_size)
{
    // Assumes `f` is currently positioned exactly at the start of the
    // {0xFF, 0xFE, 0xFD} directory-list marker (which is where
    // get_directory_list() leaves it). Consumes that marker, then reads
    // everything up to (but not including) the next marker
    // {0x80, 0x81, 0xAF} - i.e. the file-metadata section - into a heap
    // buffer. `cursor_count` is set to the file offset where THAT marker
    // begins, so the caller can hand it straight to
    // extract_segments_from_stream(), which itself consumes that marker
    // before reading the raw file data that follows it.

    // Safety check for all required pointer arguments.
    if (f == NULL || cursor_count == NULL || output_size == NULL)
    {
        fprintf(stderr, "Invalid arguments provided to get_next_segment\n");
        return NULL;
    }

    // Clear output parameters early.
    *cursor_count = -1;
    *output_size = 0;

    // Step 1: Read and verify the initial sequence {0xFF, 0xFE, 0xFD} to move past it.
    unsigned char expected_start[3] = {0xFF, 0xFE, 0xFD};
    for (int i = 0; i < 3; i++)
    {
        int check_byte = fgetc(f);
        if (check_byte == EOF || (unsigned char)check_byte != expected_start[i])
        {
            fprintf(stderr, "Error: File pointer is not aligned at the expected {0xFF, 0xFE, 0xFD} marker.\n");
            return NULL;
        }
    }

    // Step 2: Define terminal marker sequence.
    const unsigned char target[3] = {0x80, 0x81, 0xAF};
    size_t capacity = 16;
    size_t size = 0;

    unsigned char *buffer = malloc(capacity * sizeof(unsigned char));
    if (!buffer)
    {
        perror("Initial allocation failed");
        return NULL;
    }

    int byte;
    bool found = false;

    // Step 3: Stream file bytes into the new segment array.
    while ((byte = fgetc(f)) != EOF)
    {
        if (size >= capacity)
        {
            size_t new_capacity = capacity * 2;
            unsigned char *temp = realloc(buffer, new_capacity * sizeof(unsigned char));
            if (!temp)
            {
                perror("Reallocation failed");
                free(buffer);
                return NULL;
            }
            buffer = temp;
            capacity = new_capacity;
        }

        buffer[size] = (unsigned char)byte;
        size++;

        // Track and check the terminal sequence {0x80, 0x81, 0xAF}.
        if (size >= 3)
        {
            if (buffer[size - 3] == target[0] &&
                buffer[size - 2] == target[1] &&
                buffer[size - 1] == target[2])
            {
                found = true;
                break;
            }
        }
    }

    if (found)
    {
        // Strip the terminal marker bytes from the data payload count.
        size_t data_size = size - 3;

        // Position file cursor right BEFORE the terminal marker.
        if (fseek(f, -3, SEEK_CUR) == 0)
        {
            *cursor_count = ftell(f);
        }
        else
        {
            *cursor_count = ftell(f) - 3;
        }

        // Shrink the buffer to fit the exact payload size.
        if (data_size > 0)
        {
            unsigned char *shrunk_buffer = realloc(buffer, data_size * sizeof(unsigned char));
            if (shrunk_buffer)
            {
                buffer = shrunk_buffer;
            }
        }
        else
        {
            free(buffer);
            buffer = NULL;
        }

        *output_size = data_size;
        return buffer;
    }
    else
    {
        fprintf(stderr, "Terminal sequence delimiter {0x80, 0x81, 0xAF} not found.\n");
        free(buffer);
        return NULL;
    }
}

char **parse_null_separated_strings(const unsigned char *buffer, size_t buffer_size, size_t *string_count)
{
    // Splits a buffer of NUL-separated text into an array of individually
    // heap-allocated, NUL-terminated C strings. Empty strings (i.e.
    // consecutive or leading NUL bytes) are skipped rather than producing
    // zero-length entries. Returns a NULL-terminated array on success (in
    // addition to reporting the count via `string_count`), or NULL on
    // failure/empty input.
    if (buffer == NULL || buffer_size == 0 || string_count == NULL)
    {
        if (string_count)
            *string_count = 0;
        return NULL;
    }

    size_t capacity = 4;
    size_t count = 0;

    char **string_list = malloc(capacity * sizeof(char *));
    if (!string_list)
    {
        perror("Initial string list allocation failed");
        *string_count = 0;
        return NULL;
    }

    size_t i = 0;
    while (i < buffer_size)
    {
        // Skip any leading or consecutive null bytes to avoid empty strings.
        if (buffer[i] == 0x00)
        {
            i++;
            continue;
        }

        // Calculate the length of the current string segment.
        size_t str_len = 0;
        while ((i + str_len) < buffer_size && buffer[i + str_len] != 0x00)
        {
            str_len++;
        }

        // Resize the pointer array if it is full.
        if (count >= capacity)
        {
            size_t new_capacity = capacity * 2;
            char **temp = realloc(string_list, new_capacity * sizeof(char *));
            if (!temp)
            {
                perror("String list reallocation failed");
                for (size_t j = 0; j < count; j++)
                {
                    free(string_list[j]);
                }
                free(string_list);
                *string_count = 0;
                return NULL;
            }
            string_list = temp;
            capacity = new_capacity;
        }

        // Allocate memory for the individual string (+1 for the null-terminator).
        string_list[count] = malloc((str_len + 1) * sizeof(char));
        if (!string_list[count])
        {
            perror("String allocation failed");
            for (size_t j = 0; j < count; j++)
            {
                free(string_list[j]);
            }
            free(string_list);
            *string_count = 0;
            return NULL;
        }

        // Copy the data segment and explicitly append the null-terminator.
        memcpy(string_list[count], &buffer[i], str_len);
        string_list[count][str_len] = '\0';

        count++;
        i += str_len; // Skip past the characters we just read.
    }

    // Shrink the pointer list down to size and append a NULL sentinel at the end.
    char **final_list = realloc(string_list, (count + 1) * sizeof(char *));
    if (final_list)
    {
        string_list = final_list;
    }
    string_list[count] = NULL;

    *string_count = count;
    return string_list;
}

char **parse_null_separated_files(const unsigned char *buffer, size_t buffer_size, size_t *file_count)
{
    // File metadata (path/offset/size triples) uses exactly the same
    // NUL-separated encoding as the directory list, so this simply
    // delegates to parse_null_separated_strings() instead of duplicating
    // the same parsing loop a second time (the original had two
    // byte-for-byte identical copies of this logic - a maintenance trap,
    // since a fix applied to one could easily be forgotten in the other).
    return parse_null_separated_strings(buffer, buffer_size, file_count);
}

SplitFilesResult split_files_by_three(char **parsed_files, size_t total_count)
{
    // Splits the flat [path, offset, size, path, offset, size, ...] array
    // produced by parse_null_separated_files() into three parallel arrays,
    // one per field, via strdup'd deep copies (the caller of this function
    // remains responsible for freeing `parsed_files` separately).
    SplitFilesResult result = {NULL, 0, NULL, 0, NULL, 0};

    if (parsed_files == NULL || total_count == 0)
    {
        return result;
    }

    // Calculate maximum possible sizes needed for each bucket to allocate memory cleanly.
    size_t max_cap1 = (total_count + 2) / 3;
    size_t max_cap2 = (total_count + 1) / 3;
    size_t max_cap3 = total_count / 3;

    // Allocate the container arrays.
    if (max_cap1 > 0)
        result.group1 = malloc(max_cap1 * sizeof(char *));
    if (max_cap2 > 0)
        result.group2 = malloc(max_cap2 * sizeof(char *));
    if (max_cap3 > 0)
        result.group3 = malloc(max_cap3 * sizeof(char *));

    // Handle allocation failure checks.
    if ((max_cap1 > 0 && !result.group1) ||
        (max_cap2 > 0 && !result.group2) ||
        (max_cap3 > 0 && !result.group3))
    {
        perror("Allocation failed during file splitting");
        free(result.group1);
        free(result.group2);
        free(result.group3);
        SplitFilesResult empty = {NULL, 0, NULL, 0, NULL, 0};
        return empty;
    }

    // Distribute strings into their respective buckets using deep copy (strdup).
    for (size_t i = 0; i < total_count; i++)
    {
        if (parsed_files[i] == NULL)
            continue;

        // strdup allocates and copies the string layout cleanly. Requires
        // _POSIX_C_SOURCE (defined at the top of this file) to be properly
        // declared under a strict C standard - see the comment up there.
        char *string_copy = strdup(parsed_files[i]);
        if (!string_copy)
        {
            perror("String duplication failed during splitting");
            continue; // Out of memory is effectively unrecoverable here; skip this entry rather than crash.
        }

        // Apply modulo tracking logic (0 -> Group 1, 1 -> Group 2, 2 -> Group 3).
        switch (i % 3)
        {
        case 0:
            result.group1[result.size1] = string_copy;
            result.size1++;
            break;
        case 1:
            result.group2[result.size2] = string_copy;
            result.size2++;
            break;
        case 2:
            result.group3[result.size3] = string_copy;
            result.size3++;
            break;
        }
    }

    return result;
}

// Convenience helper function to cleanly free the SplitFilesResult memory structure.
void free_split_result(SplitFilesResult *result)
{
    if (result == NULL)
        return;

    for (size_t i = 0; i < result->size1; i++)
        free(result->group1[i]);
    free(result->group1);

    for (size_t i = 0; i < result->size2; i++)
        free(result->group2[i]);
    free(result->group2);

    for (size_t i = 0; i < result->size3; i++)
        free(result->group3[i]);
    free(result->group3);
}

// Frees a NULL-terminated array of heap strings, as returned by
// parse_null_separated_strings()/parse_null_separated_files(). The original
// code left these permanently commented-out at both call sites ("to avoid a
// double free"), which just leaked the memory instead - harmless for a
// short-lived CLI process, but worth having a real, safe way to clean up.
void free_string_list(char **list, size_t count)
{
    if (list == NULL)
        return;
    for (size_t i = 0; i < count; i++)
    {
        free(list[i]);
    }
    free(list);
}

int main(int argc, char *argv[])
{
    // 1. Safety check: ensure the user provided all 3 required arguments.
    if (argc < 4)
    {
        printf("Usage: %s <work_to_do> <directoryPath> <archive_name>\n", argv[0]);
        return 1;
    }
    char *work_to_do = argv[1];
    char *directoryPath = argv[2];

    // 2. Safe concatenation: buffer large enough for argv[3] + ".zaf" + null terminator.
    char archive_name[256];
    snprintf(archive_name, sizeof(archive_name), "%s.zaf", argv[3]);

    if (strcmp(work_to_do, "pack") == 0 || strcmp(work_to_do, "PACK") == 0)
    {
        FILE *f = fopen(archive_name, "wb");
        if (f == NULL)
        {
            perror("Failed to open archive file");
            return 1;
        }

        initial_magic_number_writer(f);

        int dir_count;
        char **paths1 = write_metadata1_to_file(directoryPath, f, &dir_count);
        freeDirectoryStructure(paths1, dir_count);

        incompatible_hex_byte_writer_for_directories(f);

        int file_meta_count;
        char **paths2 = write_metadata2_to_file(directoryPath, f, &file_meta_count);
        incompatible_hex_byte_writer_for_files(f);
        int failed_files = write_documents((const char **)paths2, file_meta_count, f);
        freeFiles(paths2, file_meta_count);

        fclose(f);

        if (failed_files > 0)
        {
            // The archive was still written, but some file bytes couldn't be
            // read from disk - the metadata section already promises sizes
            // for them, so the archive is desynchronised from that point on
            // and everything packed after the first failure will unpack
            // corrupted. Surface this loudly rather than letting it look
            // like a clean pack.
            fprintf(stderr, "Warning: %d file(s) failed to pack correctly - the archive is likely corrupt.\n", failed_files);
            return 1;
        }

        printf("Packed '%s' into '%s'.\n", directoryPath, archive_name);
    }
    else if (strcmp(work_to_do, "unpack") == 0 || strcmp(work_to_do, "UNPACK") == 0)
    {
        // ------------------------------------------------------------------------
        // PIPELINE EXECUTION
        // ------------------------------------------------------------------------
        FILE *f = fopen(archive_name, "rb");
        if (f == NULL)
        {
            perror("Failed to open archive file");
            return 1;
        }

        // Validate the header before doing anything else - a mismatched
        // magic number/version means we shouldn't try to parse the rest of
        // the file at all, since every downstream offset assumption would
        // be meaningless. read_magic_bytes() leaves the file position right
        // after the header on success, which is also where get_directory_list()
        // expects to start from.
        if (!read_magic_bytes(f))
        {
            fprintf(stderr, "'%s' is not a valid ZAF archive (or was built with an incompatible version).\n", archive_name);
            fclose(f);
            return 1;
        }

        int exit_code = 0;
        long cursor_pos = 0;
        size_t raw_buffer_size = 0;

        // STEP 1: Process and parse the directories segment.
        printf("[Pipeline] Executing get_directory_list...\n");
        unsigned char *raw_dir_buf = get_directory_list(f, &cursor_pos, &raw_buffer_size);

        if (raw_dir_buf != NULL)
        {
            size_t total_dirs = 0;
            char **parsed_dirs = parse_null_separated_strings(raw_dir_buf, raw_buffer_size, &total_dirs);
            free(raw_dir_buf); // Clean up intermediate raw extraction buffer immediately.

            if (parsed_dirs != NULL)
            {
                printf("[Pipeline] Sending %zu directories out to filesystem creation engine...\n", total_dirs);
                create_directories_from_c((const char **)parsed_dirs, total_dirs);
                free_string_list(parsed_dirs, total_dirs);
            }
        }
        else
        {
            fprintf(stderr, "[Pipeline Error] Failed fetching directory segment.\n");
            exit_code = 1;
        }

        // STEP 2: Process and parse the file-metadata segment. get_next_segment()
        // expects the file position to still be sitting at the {0xFF, 0xFE, 0xFD}
        // marker, which get_directory_list() guarantees - no extra seeking needed
        // here (an earlier version tried to manually track that with
        // `cursor_pos += 3`, but that adjustment was thrown away anyway since
        // get_next_segment() always overwrites cursor_pos itself; it's been
        // removed as dead, misleading code).
        printf("\n[Pipeline] Moving to get_next_segment...\n");
        unsigned char *raw_file_buf = get_next_segment(f, &cursor_pos, &raw_buffer_size);

        if (raw_file_buf != NULL)
        {
            size_t total_meta_strings = 0;
            char **parsed_meta_files = parse_null_separated_files(raw_file_buf, raw_buffer_size, &total_meta_strings);
            free(raw_file_buf); // Clean up raw metadata buffer immediately.

            // STEP 3: Distribute metadata & trigger the segment-extraction engine.
            if (parsed_meta_files != NULL)
            {
                printf("[Pipeline] Distributing %zu split keys into modulo-3 structural arrays...\n", total_meta_strings);
                SplitFilesResult structured_groups = split_files_by_three(parsed_meta_files, total_meta_strings);
                free_string_list(parsed_meta_files, total_meta_strings);

                printf("[Pipeline] Invoking C++ extraction pipeline at file offset index: %ld\n", cursor_pos);
                int written = extract_segments_from_stream(structured_groups, f, cursor_pos);
                printf("[Pipeline] Execution complete. Extracted files securely built on disk: %d\n", written);

                if ((size_t)written < structured_groups.size1)
                {
                    fprintf(stderr, "Warning: expected to extract %zu file(s) but only wrote %d - archive may be truncated or malformed.\n",
                            structured_groups.size1, written);
                    exit_code = 1;
                }

                free_split_result(&structured_groups);
            }
            else
            {
                fprintf(stderr, "[Pipeline Error] No file metadata could be parsed.\n");
                exit_code = 1;
            }
        }
        else
        {
            fprintf(stderr, "[Pipeline Error] Failed fetching file metadata segment.\n");
            exit_code = 1;
        }

        // Always close the archive exactly once, regardless of which path
        // above was taken - the original code only closed it inside one
        // nested success branch, leaking the handle on every error path.
        fclose(f);
        return exit_code;
    }
    else
    {
        printf("Invalid work_to_do argument. Use 'pack' or 'unpack'.\n");
        return 1;
    }

    return 0;
}
