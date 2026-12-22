#pragma once

#include <string>

// Clears the reading cache for a book file if its extension is recognized
// (EPUB, TXT, Markdown, MOBI, PDF or XTC). Does nothing for other file types.
// For all but XTC, every cache the path has had goes, whatever size and date it was
// made for, so it may be called after the file was replaced.
void clearBookCache(const std::string& path);

// Call after the file at `path` is replaced or removed. If it is a custom sleep
// image (/sleep.bmp, or a file in /sleep or /.sleep), removes the converted
// copies in /.crosspoint so the next sleep converts it again.
void sleepImageChanged(const char* path);

// Returns true if the directory name matches a book cache entry.
bool isBookCacheDirectoryName(const char* name);

// Delete a local book and its local clipping state after the file is removed.
bool removeBookFile(const std::string& path);
