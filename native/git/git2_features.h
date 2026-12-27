// What libgit2 is built with, in place of what its CMake files find out: its own parts, and no network of its own (network.c).
#pragma once
#if __SIZEOF_POINTER__ == 8
#define GIT_ARCH_64 1
#else
#define GIT_ARCH_32 1
#endif
#define GIT_THREADS 1 // Without them it can begin only eight times. It starts none by itself.
#define GIT_USE_NSEC 1
#if defined __APPLE__
#define GIT_USE_STAT_MTIMESPEC 1
#define GIT_QSORT_BSD
#elif !defined _WIN32
#define GIT_USE_STAT_MTIM 1
#ifndef __ANDROID__ // Since version 36 only.
#define GIT_QSORT_GNU
#endif
#endif
#if defined __EMSCRIPTEN__ || defined __linux__ && !defined __ANDROID__ // The others have /dev/urandom.
#define GIT_RAND_GETENTROPY 1
#endif
#ifndef _WIN32
#define GIT_USE_FUTIMENS 1
#define GIT_IO_POLL 1
#define GIT_IO_SELECT 1
#else
#define GIT_IO_WSAPOLL 1
#endif
#define GIT_REGEX_BUILTIN 1
#define GIT_HTTPPARSER_BUILTIN 1
#define GIT_SHA1_COLLISIONDETECT 1
#define GIT_SHA256_BUILTIN 1
#define GIT_COMPRESSION_BUILTIN 1
