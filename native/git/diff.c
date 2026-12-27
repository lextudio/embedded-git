// Differences, for people and for programs.
#include "git.h"

#define RED "\x1b[31m"
#define GREEN "\x1b[32m"
#define CYAN "\x1b[36m"
#define BOLD "\x1b[1m"

static int print_line(const git_diff_delta *delta, const git_diff_hunk *hunk, const git_diff_line *line, void *_)
{
	char origin = line->origin;
	const char *paint = !is_terminal ? "" : origin == '+' ? GREEN : origin == '-' ? RED : origin == GIT_DIFF_LINE_FILE_HDR ? BOLD : origin == GIT_DIFF_LINE_HUNK_HDR ? CYAN : "";
	size_t length = line->content_len;
	int ends = length && line->content[length - 1] == '\n';
	put_text(out, paint);
	if (origin == '+' || origin == '-' || origin == ' ')
		put_char(out, origin);
	put(out, line->content, length - ends);
	put_text(out, *paint ? "\x1b[0m" : "");
	if (ends)
		put_char(out, '\n');
	return 0;
}

static void find_renames(git_diff *diff)
{
	git_diff_find_options options = GIT_DIFF_FIND_OPTIONS_INIT;
	options.flags = GIT_DIFF_FIND_RENAMES;
	check(git_diff_find_similar(diff, &options));
}

static void print_patches(git_diff *diff)
{
	for (size_t i = 0; i < git_diff_num_deltas(diff); i++) {
		const git_diff_delta *delta = git_diff_get_delta(diff, i);
		git_patch *patch;
		if (delta->status == GIT_DELTA_CONFLICTED) {
			say(out, "* Unmerged path %s\n", delta->new_file.path ? delta->new_file.path : delta->old_file.path);
			continue;
		}
		check(git_patch_from_diff(&patch, diff, i));
		if (patch)
			check(git_patch_print(patch, print_line, NULL));
		git_patch_free(patch);
	}
}

void print_diff(git_diff *diff, int has_stat, int has_names)
{
	print_diff_as(diff, &(diff_format_t){ .has_stat = has_stat && !has_names, .names = has_names, .has_patch = !has_stat && !has_names, .has_renames = 1 });
}

void print_summary(git_diff *diff)
{
	git_diff_stats *stats;
	git_buf text = GIT_BUF_INIT;
	find_renames(diff);
	check(git_diff_get_stats(&stats, diff));
	check(git_diff_stats_to_buf(&text, stats, GIT_DIFF_STATS_SHORT | GIT_DIFF_STATS_INCLUDE_SUMMARY, 80));
	put_text(out, text.ptr);
}

static const char *print_id(const git_diff_file *file, int is_full)
{
	if (is_full)
		return git_oid_tostr_s(&file->id);
	return file->flags & GIT_DIFF_FLAG_VALID_ID ? short_id(&file->id) : "0000000";
}

static void print_raw(git_diff *diff, const diff_format_t *format)
{
	char end = format->is_z ? 0 : '\n', middle = format->is_z ? 0 : '\t';
	for (size_t i = 0; i < git_diff_num_deltas(diff); i++) {
		const git_diff_delta *delta = git_diff_get_delta(diff, i);
		char kind = delta->status == GIT_DELTA_CONFLICTED ? 'U' : git_diff_status_char(delta->status);
		int is_moved = kind == 'R' || kind == 'C';
		say(out, ":%06o %06o %s", delta->old_file.mode, delta->new_file.mode, print_id(&delta->old_file, format->has_full_ids));
		say(out, " %s %c", print_id(&delta->new_file, format->has_full_ids), kind);
		if (is_moved)
			say(out, "%03d", delta->similarity);
		put_char(out, middle);
		if (is_moved) {
			put_text(out, delta->old_file.path);
			put_char(out, middle);
		}
		put_text(out, delta->new_file.path);
		put_char(out, end);
	}
}

static void print_numbers(git_diff *diff, const diff_format_t *format)
{
	for (size_t i = 0; i < git_diff_num_deltas(diff); i++) {
		const git_diff_delta *delta = git_diff_get_delta(diff, i);
		git_patch *patch;
		size_t added = 0, removed = 0;
		check(git_patch_from_diff(&patch, diff, i));
		if (patch)
			check(git_patch_line_stats(NULL, &added, &removed, patch));
		if ((patch ? git_patch_get_delta(patch) : delta)->flags & GIT_DIFF_FLAG_BINARY)
			say(out, "-\t-\t");
		else
			say(out, "%zu\t%zu\t", added, removed);
		git_patch_free(patch);
		if (delta->status == GIT_DELTA_RENAMED || delta->status == GIT_DELTA_COPIED) {
			if (format->is_z)
				put_char(out, 0);
			put_text(out, delta->old_file.path);
			put(out, format->is_z ? "" : " => ", format->is_z ? 1 : 4);
		}
		put_text(out, delta->new_file.path);
		put_char(out, format->is_z ? 0 : '\n');
	}
}

void print_diff_as(git_diff *diff, const diff_format_t *format)
{
	if (format->has_renames)
		find_renames(diff);
	if (format->has_raw)
		print_raw(diff, format);
	if (format->has_numbers)
		print_numbers(diff, format);
	for (size_t i = 0; format->names && i < git_diff_num_deltas(diff); i++) {
		const git_diff_delta *delta = git_diff_get_delta(diff, i);
		if (format->names > 1)
			say(out, "%c%c", git_diff_status_char(delta->status), format->is_z ? 0 : '\t');
		put_text(out, delta->new_file.path);
		put_char(out, format->is_z ? 0 : '\n');
	}
	if (format->has_stat) {
		git_diff_stats *stats;
		git_buf text = GIT_BUF_INIT;
		check(git_diff_get_stats(&stats, diff));
		check(git_diff_stats_to_buf(&text, stats, GIT_DIFF_STATS_FULL | (format->has_summary ? GIT_DIFF_STATS_INCLUDE_SUMMARY : 0), 80));
		put_text(out, text.ptr);
		git_buf_dispose(&text);
		git_diff_stats_free(stats);
	}
	if (format->has_patch)
		print_patches(diff);
}

/** Takes the options that all commands with differences have. */
static diff_format_t take_format(arguments_t *arguments, git_diff_options *options)
{
	diff_format_t format = {
		.has_patch = take_flag(arguments, "-p") | take_flag(arguments, "-u") | take_flag(arguments, "--patch"), .has_stat = take_flag(arguments, "--stat"),
		.has_raw = take_flag(arguments, "--raw"), .has_numbers = take_flag(arguments, "--numstat"), .is_z = take_flag(arguments, "-z"),
		.names = take_flag(arguments, "--name-only") ? 1 : take_flag(arguments, "--name-status") ? 2 : 0,
	};
	format.has_renames = take_flag(arguments, "-M") | take_flag(arguments, "--find-renames");
	// There are no other programs and no colors, and a submodule is always shown by its commit.
	static const char *usual[] = { "--no-ext-diff", "--no-textconv", "--no-color", "--submodule=short" };
	for (size_t i = 0; i < sizeof usual / sizeof *usual; i++)
		take_flag(arguments, usual[i]);
	char *value = take_value(arguments, "--unified");
	for (int i = 0; i < arguments->separator && !value; i++) {
		if (!strncmp(arguments->values[i], "-U", 2)) {
			value = arguments->values[i] + 2;
			take_flag(arguments, arguments->values[i]);
		}
	}
	if (value) {
		char *end;
		unsigned long lines = strtoul(value, &end, 10);
		if (!*value || *end)
			fail(129, "error: --unified expects a number");
		options->context_lines = lines < 1000000000 ? (uint32_t)lines : 1000000000; // xdiff doubles it.
		format.has_patch = 1;
	}
	if ((value = take_value(arguments, "--src-prefix")))
		options->old_prefix = value;
	if ((value = take_value(arguments, "--dst-prefix")))
		options->new_prefix = value;
	if (!format.has_patch)
		options->flags |= GIT_DIFF_INCLUDE_TYPECHANGE; // A patch deletes the one and adds the other.
	return format;
}

static int has_format(const diff_format_t *format) { return format->has_patch | format->has_stat | format->has_raw | format->has_numbers | format->names; }

// ---- Two files, or two objects, that need not be in the repository

typedef struct { char *text; size_t length; unsigned mode; } content_t;

static content_t read_content(const char *path)
{
	content_t content = { 0 };
	if (!strcmp(path, "/dev/null"))
		return content;
	const char *full = to_full_path(path);
	if (!exists(full))
		fail(128, "error: Could not access '%s'", path);
	content.mode = file_mode(full);
	if (content.mode != GIT_FILEMODE_BLOB && content.mode != GIT_FILEMODE_BLOB_EXECUTABLE && content.mode != GIT_FILEMODE_LINK)
		fail(128, "error: '%s' is not a file, and this git compares only files", path);
	content.text = read_file(full, &content.length);
	git_filter_list *filters = NULL;
	if (content.mode != GIT_FILEMODE_LINK)
		check(git_filter_list_load(&filters, repository, NULL, to_repository_path(path), GIT_FILTER_TO_ODB, GIT_FILTER_DEFAULT));
	if (filters) { // The line ends that the repository would get.
		git_buf clean = GIT_BUF_INIT;
		check(git_filter_list_apply_to_buffer(&clean, filters, content.text, content.length));
		content.text = clean.ptr;
		content.length = clean.size;
	}
	return content;
}

static int diff_files(arguments_t *arguments, const git_diff_options *options)
{
	if (arguments->count != 2)
		fail(129, "usage: git diff --no-index <file> <file>");
	const char *paths[] = { arguments->values[0], arguments->values[1] };
	content_t old = read_content(paths[0]), new = read_content(paths[1]);
	if (!old.mode && !new.mode)
		return 0;
	git_patch *patch;
	check(git_patch_from_buffers(&patch, old.text, old.length, old.mode ? paths[0] : NULL, new.text, new.length, new.mode ? paths[1] : NULL, options));
	git_diff_delta *delta = (git_diff_delta *)git_patch_get_delta(patch); // It takes all for usual files.
	if (delta->status == GIT_DELTA_UNMODIFIED && old.mode == new.mode)
		return 0;
	delta->old_file.mode = old.mode;
	delta->new_file.mode = new.mode;
	check(git_patch_print(patch, print_line, NULL));
	return 1;
}

static int diff_blobs(git_object **blobs, char **names, const git_diff_options *options)
{
	git_patch *patch;
	check(git_patch_from_blobs(&patch, (git_blob *)blobs[0], names[0], (git_blob *)blobs[1], names[1], options));
	return check(git_patch_print(patch, print_line, NULL));
}

// ---- The commands

int run_diff(arguments_t *arguments)
{
	git_diff_options options = GIT_DIFF_OPTIONS_INIT;
	int staged = take_flag(arguments, "--staged") | take_flag(arguments, "--cached"), has_files = take_flag(arguments, "--no-index");
	diff_format_t format = take_format(arguments, &options);
	if (!has_format(&format))
		format.has_patch = 1;
	format.has_renames = 1;
	int separator = end_options(arguments), first = 0;
	if (has_files)
		return diff_files(arguments, &options);
	git_tree *trees[2] = { 0 };
	git_object *object, *blobs[2] = { 0 };
	while (first < 2 && first < arguments->count && (separator < 0 || first < separator)) {
		char *revision = arguments->values[first], *dots = strstr(revision, "..");
		if (dots && !first) {
			git_revspec range;
			if (git_revparse(&range, repository, revision) < 0)
				fail(128, "fatal: ambiguous argument '%s': unknown revision or path not in the working tree.", revision);
			if (range.flags & GIT_REVSPEC_MERGE_BASE) {
				git_oid base;
				check(git_merge_base(&base, repository, git_object_id(range.from), git_object_id(range.to)));
				check(git_object_lookup(&range.from, repository, &base, GIT_OBJECT_COMMIT));
			}
			check(git_object_peel((git_object **)&trees[0], range.from, GIT_OBJECT_TREE));
			check(git_object_peel((git_object **)&trees[1], range.to, GIT_OBJECT_TREE));
			first = 1;
			break;
		}
		if (git_revparse_single(&object, repository, revision) < 0) {
			if (separator >= 0 || !exists(to_full_path(revision)))
				fail(128, "fatal: ambiguous argument '%s': unknown revision or path not in the working tree.", revision);
			break;
		}
		if (git_object_type(object) == GIT_OBJECT_BLOB)
			blobs[first++] = object;
		else
			check(git_object_peel((git_object **)&trees[first++], object, GIT_OBJECT_TREE));
	}
	if (blobs[0] && blobs[1] && arguments->count == 2)
		return diff_blobs(blobs, arguments->values, &options);
	if (blobs[0] || blobs[1])
		fail(129, "error: this git compares a file's content only with another one");
	options.pathspec = to_paths(arguments, first);
	options.flags |= GIT_DIFF_DISABLE_PATHSPEC_MATCH;
	git_diff *diff;
	git_commit *head;
	if (trees[1])
		check(git_diff_tree_to_tree(&diff, repository, trees[0], trees[1], &options));
	else if (staged) {
		if (!trees[0] && (head = find_head()))
			check(git_commit_tree(&trees[0], head));
		check(git_diff_tree_to_index(&diff, repository, trees[0], NULL, &options));
	} else if (trees[0])
		check(git_diff_tree_to_workdir_with_index(&diff, repository, trees[0], &options));
	else
		check(git_diff_index_to_workdir(&diff, repository, NULL, &options));
	print_diff_as(diff, &format);
	return 0;
}

int run_diff_tree(arguments_t *arguments)
{
	git_diff_options options = GIT_DIFF_OPTIONS_INIT;
	int has_id = !take_flag(arguments, "--no-commit-id"), has_root = take_flag(arguments, "--root");
	take_flag(arguments, "-r"); // Always.
	diff_format_t format = take_format(arguments, &options);
	if (!has_format(&format))
		format.has_raw = 1;
	format.has_full_ids = 1;
	int separator = end_options(arguments), first = 0;
	git_object *objects[2] = { 0 };
	while (first < 2 && first < arguments->count && (separator < 0 || first < separator)) {
		if (separator < 0 && first && git_revparse_single(&objects[first], repository, arguments->values[first]) < 0)
			break;
		objects[first] = find_object(arguments->values[first], GIT_OBJECT_ANY);
		first++;
	}
	if (!first)
		fail(129, "usage: git diff-tree [--root] <commit> [<commit>] [--] [<path>...]");
	git_tree *before = NULL, *after;
	if (first == 2) {
		check(git_object_peel((git_object **)&before, objects[0], GIT_OBJECT_TREE));
		check(git_object_peel((git_object **)&after, objects[1], GIT_OBJECT_TREE));
	} else {
		git_commit *commit, *parent;
		check(git_object_peel((git_object **)&commit, objects[0], GIT_OBJECT_COMMIT));
		unsigned parents = git_commit_parentcount(commit);
		if (parents > 1 || (!parents && !has_root))
			return 0;
		check(git_commit_tree(&after, commit));
		if (parents) {
			check(git_commit_parent(&parent, commit, 0));
			check(git_commit_tree(&before, parent));
		}
		if (has_id)
			say(out, "%s%c", git_oid_tostr_s(git_commit_id(commit)), format.is_z ? 0 : '\n');
	}
	options.pathspec = to_paths(arguments, first);
	options.flags |= GIT_DIFF_DISABLE_PATHSPEC_MATCH;
	git_diff *diff;
	check(git_diff_tree_to_tree(&diff, repository, before, after, &options));
	print_diff_as(diff, &format);
	return 0;
}
