// The program `git` as a function: it runs in the process of its caller, on libgit2.
#pragma once
#include <stddef.h>

#ifdef _WIN32
#define EMBEDDED_GIT_API __declspec(dllexport)
#else
#define EMBEDDED_GIT_API __attribute__((visibility("default")))
#endif

/** What a command asks of its caller, always on the thread of embedded_git_run. All functions but is_cancelled and input must be there. */
typedef struct {
	void *state;
	/** Output, in UTF-8. */
	void (*write)(void *state, int is_error, const char *text, size_t length);
	/**
	 * How far a long command is with `name`, a repository or a submodule. The phases are "receive", "resolve", "files" and "send"; bytes is 0 where
	 * nobody counts them.
	 */
	void (*progress)(void *state, const char *name, const char *phase, double done, double total, double bytes);
	/** Makes a request over HTTPS, with the credentials that the address needs. Gives the status of the answer, or 0. */
	int (*open)(void *state, const char *method, const char *address, const void *body, size_t length);
	/** Reads the answer. Gives the number of bytes, 0 at the end, or -1. */
	int (*read)(void *state, void *into, size_t length);
	/** Why the last request did not get the status 200. `into` gets a text that ends with 0. */
	void (*reason)(void *state, char *into, size_t length);
	/** May be NULL. Transfers end when it gives something else than 0. */
	int (*is_cancelled)(void *state);
	/** Reads the standard input, for the few commands that want it. Gives the number of bytes, 0 at the end, or -1. NULL if there is none. */
	int (*input)(void *state, void *into, size_t length);
} embedded_git_host;

/**
 * Runs one command and gives its exit code. Only one can run at a time in a process.
 * @param folder The full path of the folder to run in. The process's own does not matter.
 * @param home The full path of the folder with .gitconfig; NULL for the user's.
 * @param is_terminal The output gets colors, and log ends after a while, as there is no pager.
 * @param arguments What follows "git".
 */
EMBEDDED_GIT_API int embedded_git_run(const char *folder, const char *home, int is_terminal, int count, const char *const *arguments, const embedded_git_host *host);
