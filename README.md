# ZAF

**WATCH THE BUILD** https://www.youtube.com/watch?v=Y7Yr9n2ne7s

**ZAF** is a custom archive/container format built from scratch in C and C++.

The project started as an experiment in understanding how archive formats work internally — from metadata and file records to offsets and raw file bytes.

ZAF v1.0 is a working implementation capable of packing a directory into a `.zaf` archive and unpacking it again.

## Features

- Custom `.zaf` archive format
- Recursive directory support
- File and directory metadata
- File offsets and sizes stored in the archive
- Binary-safe file streaming
- Pack and unpack operations
- C/C++ implementation
- Versioned archive format
- 8 KB streaming buffer

## Archive Structure

A ZAF archive is organized roughly as:

```text
┌─────────────────────────┐
│ Magic Number            │
├─────────────────────────┤
│ Version                 │
├─────────────────────────┤
│ Directory Metadata      │
├─────────────────────────┤
│ File Metadata           │
├─────────────────────────┤
│ File Data               │
└─────────────────────────┘
```

The file metadata stores:

```text
[path, offset, size]
```

for each archived file.

The current unpacker reads the file-data section sequentially using the stored file sizes.

## ZAF Version

Current version:

**ZAF 1.0**

The major and minor version numbers are stored directly in the archive header.

The versioning scheme is:

- **MAJOR** — breaking changes to the on-disk format
- **MINOR** — backwards-compatible changes

## Building

### Requirements

- GCC
- G++
- C11 support
- C++17 support

Build using:

```bash
./build.sh
```

Or clean the build artifacts:

```bash
./build.sh clean
```

The resulting executable is:

```text
./zaf
```

## Usage

### Pack a directory

```bash
./zaf pack <directoryPath> <archiveName>
```

Example:

```bash
./zaf pack testsrc my_archive
```

This creates:

```text
my_archive.zaf
```

### Unpack an archive

```bash
./zaf unpack <directoryPath> <archiveName>
```

## Project Structure

```text
.
├── main.c
├── create_directories.cpp
├── directory_structure.cpp
├── file_creator.cpp
├── headers/
│   ├── version.h
│   └── zaf_types.h
├── build.sh
└── README.md
```

### Main components

**`main.c`**

Contains the core ZAF format logic, archive creation, metadata handling, and unpacking pipeline.

**`directory_structure.cpp`**

Handles recursive directory traversal and construction of directory/file metadata.

**`create_directories.cpp`**

Handles directory creation during extraction.

**`file_creator.cpp`**

Handles extraction of archived file data.

**`headers/version.h`**

Defines the ZAF format version and streaming buffer size.

**`headers/zaf_types.h`**

Contains shared data structures used across the C/C++ boundary.

## Status

**ZAF v1.0 — Complete**

The current version is a working first implementation of the format.

Future versions may introduce additional capabilities such as compression, integrity checking, random-access extraction, or other improvements.

## Why ZAF?

ZAF was built primarily as an exploration of how file formats and archive containers work at a lower level.

Instead of relying on an existing archive format, the goal was to design the structure, write the metadata, calculate file positions, store the raw bytes, and build the corresponding unpacker from scratch.

---

**Built from bytes up.**
