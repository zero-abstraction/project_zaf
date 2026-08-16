#ifndef ZAF_VERSION_H
#define ZAF_VERSION_H

/* ZAF container format version, stored as two bytes in the file header
   (right after the 4-byte magic number). Bump MINOR for backwards-compatible
   changes, MAJOR when the on-disk layout changes in a breaking way. */
#define VERSION_NUMBER_BYTES_MAJOR 0x01
#define VERSION_NUMBER_BYTES_MINOR 0x00

/* Chunk size (in bytes) used when streaming file contents in/out of the
   archive. Larger values mean fewer read/write syscalls but more memory
   per copy operation. */
#define BUFFER_SIZE_FOR_READING 8192

#endif /* ZAF_VERSION_H */
