#pragma once
#include <git2.h>
#include "embedded_git.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__MINGW32__) && !defined(__MINGW_PRINTF_FORMAT)
#define __MINGW_PRINTF_FORMAT printf
#endif
#ifdef __MINGW32__
#define FORMATTED(text, values) __attribute__((format(__MINGW_PRINTF_FORMAT, text, values)))
#else
#define FORMATTED(text, values) __attribute__((format(printf, text, values)))
#endif

int run_command(const char *folder, const char *home, int is_terminal, int count, char **arguments);
int register_network(void);
void unregister_network(void);

// host.c
void host_write(int is_error, const char *text, size_t length);
void host_progress(const char *name, const char *phase, double done, double total, double bytes);
int host_open(const char *method, const char *address, const void *body, size_t length);
int host_read(void *into, size_t length);
void host_reason(char *into, size_t length);
int host_is_cancelled(void);
int host_input(void *into, size_t length);
/** All of the standard input, with a zero after it. */
char *read_input(size_t *length);

/** The command's output, and what else it says. */
typedef struct output output_t;
extern output_t *out, *err;
void say(output_t *output, const char *format, ...) FORMATTED(2, 3);
void say_values(output_t *output, const char *format, va_list values);
void put(output_t *output, const void *bytes, size_t length);
void put_text(output_t *output, const char *text);
void put_char(output_t *output, char character);
void flush(output_t *output);

// memory.c: all that a command does not free itself is freed when it has ended, that of libgit2 too.
void *command_malloc(size_t size), *command_calloc(size_t count, size_t size), *command_realloc(void *memory, size_t size);
void command_free(void *memory);
char *command_strdup(const char *text);
int command_asprintf(char **text, const char *format, ...) FORMATTED(2, 3);
int use_command_memory(void);
void free_all(void);
#undef strdup
#define malloc command_malloc
#define calloc command_calloc
#define realloc command_realloc
#define free command_free
#define strdup command_strdup
#define asprintf command_asprintf

// files.c
int exists(const char *path);
int is_file(const char *path);
/** Gives -1 if it could not. */
int delete_file(const char *path);
/** Those above a file of the working tree, given as the repository names it. */
void delete_empty_folders(const char *path);
/** As git has it: 0100644, 0100755, 0120000 for a link; 0 if there is nothing. */
unsigned file_mode(const char *path);
/** The content, or where a link leads, with a zero after it. */
char *read_file(const char *path, size_t *length);
/** Replaces the content of a file, or makes it, with its folders. */
void write_content(const char *path, const char *text, size_t length, int is_program);
/** A path in quotes, as git shows one with special characters. */
char *unquote(const char *path);
/** Fails if a repository cannot have this path, or if it leads through a link. */
void check_path(const char *path);
/** Closes the packs that a command has left open. */
void close_packs(void);
/** Without links on the way. */
char *to_real_path(const char *path);
void make_folder(const char *path);
void write_file(const char *path, const char *text);
/** From the folder of the command, without "." and "..". */
char *to_full_path(const char *path);

/** The time in milliseconds, from any start. */
double now(void);
/** With colors? */
extern int is_terminal;
/** -q, which every command knows. */
extern int is_quiet;
#define NOTE(...) (is_quiet ? (void)0 : say(err, __VA_ARGS__))
extern git_repository *repository;
/** Counts the commands. */
extern int run_number;

/** Ends the command. */
_Noreturn void fail(int code, const char *format, ...) FORMATTED(2, 3);
/** Ends the command with libgit2's last message if the result is an error; gives the result otherwise. */
int check(int result);

/** What is left of the command line. */
typedef struct {
	int count;
	char **values;
	/** The place of "--", or count. */
	int separator;
} arguments_t;

/** Takes the option out. */
int take_flag(arguments_t *arguments, const char *name);
/** Takes `name value` or `name=value` out, or gives NULL. */
char *take_value(arguments_t *arguments, const char *name);
/** Fails if there is an option left, takes "--" out, and gives the place where it was, or -1. */
int end_options(arguments_t *arguments);

/** The path from the working tree's root. */
char *to_repository_path(const char *path);
/** All arguments from there on, as paths. */
git_strarray to_paths(arguments_t *arguments, int first);

git_object *find_object(const char *revision, git_object_t type);
/** NULL before the first commit. */
git_commit *find_head(void);
/** Files that nobody has changed become those of the commit. Fails, and changes nothing, if others would be lost. */
void check_out_commit(git_commit *commit);
/** Fails if the user has not said who they are. */
git_signature *find_signature(void);
/** As log shows it. */
char *to_date(git_time when);
const char *short_id(const git_oid *id);

/** Prints a patch or, with stat, how much changed in each file. */
void print_diff(git_diff *diff, int has_stat, int has_names);
/** `names` is 1 for the paths, and 2 with the kind of change. */
typedef struct { int has_patch, has_stat, has_raw, has_numbers, names, is_z, has_renames, has_full_ids, has_summary; } diff_format_t;
void print_diff_as(git_diff *diff, const diff_format_t *format);
void print_summary(git_diff *diff);
void print_conflicts(git_index *index, const char *our_name, const char *their_name);

// references.c
/** The shortest name that means this reference and no other one. */
const char *shorten(const char *name);
/** The full name of what a branch follows, or NULL. The id is zero if that is not there. */
const char *find_upstream(const char *branch, git_oid *id);

// changes.c
/** --literal-pathspecs: paths are never patterns. */
extern int is_literal;
/** Takes --pathspec-from-file, and puts the paths behind a "--". */
void take_input_paths(arguments_t *arguments);
/** The index gets what the commit has, or nothing without one. */
void reset_paths(git_commit *commit, git_strarray paths);
/** Files in conflict get the content of one side. The index stays. */
void take_side(git_strarray paths, int is_ours);

/** Ends a merge, or the like, that was going on. */
void end_operation(void);

/** For a fetch, a checkout and a push, which tell the host how far they are. */
void init_fetch(git_fetch_options *options);
void init_checkout(git_checkout_options *options, unsigned strategy);

int run_clone(arguments_t *), run_fetch(arguments_t *), run_pull(arguments_t *), run_push(arguments_t *), run_merge(arguments_t *), run_remote(arguments_t *), run_submodule(arguments_t *);
int run_blame(arguments_t *), run_log(arguments_t *), run_show(arguments_t *), run_diff(arguments_t *), run_status(arguments_t *);
int run_stash(arguments_t *), run_tag(arguments_t *), run_apply(arguments_t *), run_clean(arguments_t *);
int run_diff_tree(arguments_t *), run_for_each_ref(arguments_t *), run_ls_remote(arguments_t *);
int run_ls_tree(arguments_t *), run_cat_file(arguments_t *), run_ls_files(arguments_t *), run_rev_parse(arguments_t *);
