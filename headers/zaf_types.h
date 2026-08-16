#ifndef ZAF_TYPES_H
#define ZAF_TYPES_H

#include <stddef.h>

/*
 * SplitFilesResult
 * -----------------
 * During unpacking, the flat "[path, offset, size, path, offset, size, ...]"
 * metadata list parsed from the archive is split into three parallel arrays
 * (one per field) so each field can be walked independently:
 *
 *   group1 / size1  -> file paths      (relative to the archive root)
 *   group2 / size2  -> byte offsets    (currently informational only - see
 *                                        extract_segments_from_stream, which
 *                                        reads the data section sequentially
 *                                        instead of seeking per-file)
 *   group3 / size3  -> byte sizes      (how many bytes to copy for that file)
 *
 * This struct crosses the C/C++ boundary (main.c <-> file_creator.cpp) via an
 * extern "C" function call. Previously it was typedef'd separately in both
 * files; that's a trap - if one copy's field order or types ever drifted
 * from the other, the mismatch would silently corrupt every extraction
 * because the two sides would disagree on the struct's memory layout. Both
 * files now include this single definition instead.
 */
typedef struct
{
    char **group1;
    size_t size1;

    char **group2;
    size_t size2;

    char **group3;
    size_t size3;
} SplitFilesResult;

#endif /* ZAF_TYPES_H */
