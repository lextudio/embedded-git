// Changes of the index and of files, chosen by a list of paths.
#include "git.h"

int is_literal;

void take_input_paths(arguments_t *arguments)
{
	char *from = take_value(arguments, "--pathspec-from-file");
	int is_z = take_flag(arguments, "--pathspec-file-nul");
	if (!from)
		return;
	if (arguments->separator < arguments->count)
		fail(128, "fatal: '--pathspec-from-file' and pathspec arguments cannot be used together");
	size_t length, most = 2;
	char *text = strcmp(from, "-") ? read_file(to_full_path(from), &length) : read_input(&length), separator = is_z ? 0 : '\n';
	for (size_t i = 0; i < length; i++)
		most += text[i] == separator;
	char **values = calloc(arguments->count + most + 1, sizeof *values);
	memcpy(values, arguments->values, arguments->count * sizeof *values);
	arguments->values = values;
	arguments->separator = arguments->count;
	values[arguments->count++] = "--";
	for (size_t start = 0; start < length;) {
		char *end = memchr(text + start, separator, length - start);
		size_t size = end ? (size_t)(end - text) - start : length - start;
		if (size && !is_z && text[start + size - 1] == '\r')
			text[start + size - 1] = 0;
		text[start + size] = 0; // There is one more byte than length says.
		if (text[start])
			values[arguments->count++] = text + start;
		start += size + 1;
	}
	if (arguments->count == arguments->separator + 1)
		fail(128, "fatal: No pathspec was given.");
}

void reset_paths(git_commit *commit, git_strarray paths)
{
	git_diff_options options = GIT_DIFF_OPTIONS_INIT;
	git_index *index;
	git_tree *tree = NULL;
	git_diff *diff;
	options.pathspec = paths;
	options.flags = is_literal ? GIT_DIFF_DISABLE_PATHSPEC_MATCH : 0; // git_reset_default always takes them for patterns.
	check(git_repository_index(&index, repository));
	if (commit)
		check(git_commit_tree(&tree, commit));
	check(git_diff_tree_to_index(&diff, repository, tree, index, &options));
	size_t count = git_diff_num_deltas(diff);
	for (size_t i = 0; i < count; i++) {
		const git_diff_delta *delta = git_diff_get_delta(diff, i);
		const char *path = delta->old_file.path ? delta->old_file.path : delta->new_file.path;
		if (delta->status == GIT_DELTA_CONFLICTED)
			check(git_index_conflict_remove(index, path));
		git_tree_entry *before;
		if (!tree || git_tree_entry_bypath(&before, tree, path) < 0) {
			if (delta->status != GIT_DELTA_CONFLICTED)
				check(git_index_remove(index, path, 0));
			continue;
		}
		git_index_entry entry = { .path = path, .mode = git_tree_entry_filemode(before), .id = *git_tree_entry_id(before) };
		check(git_index_add(index, &entry));
	}
	check(git_index_write(index));
}

void take_side(git_strarray paths, int is_ours)
{
	git_index *index;
	check(git_repository_index(&index, repository));
	for (size_t i = 0; i < paths.count; i++) {
		const git_index_entry *base, *ours, *theirs;
		if (!git_index_conflict_get(&base, &ours, &theirs, index, paths.strings[i]) && !(is_ours ? ours : theirs))
			fail(1, "error: path '%s' does not have %s version", paths.strings[i], is_ours ? "our" : "their");
	}
	git_checkout_options options;
	init_checkout(&options, GIT_CHECKOUT_FORCE | GIT_CHECKOUT_DONT_UPDATE_INDEX | GIT_CHECKOUT_DISABLE_PATHSPEC_MATCH | (is_ours ? GIT_CHECKOUT_USE_OURS : GIT_CHECKOUT_USE_THEIRS));
	options.paths = paths;
	check(git_checkout_index(repository, index, &options));
}

int run_clean(arguments_t *arguments)
{
	int force = take_flag(arguments, "-f") | take_flag(arguments, "--force"), is_dry = take_flag(arguments, "-n") | take_flag(arguments, "--dry-run");
	int has_folders = take_flag(arguments, "-d");
	end_options(arguments);
	if (!force && !is_dry)
		fail(128, "fatal: clean.requireForce is true and -f not given: refusing to clean");
	git_status_options options = GIT_STATUS_OPTIONS_INIT;
	options.show = GIT_STATUS_SHOW_WORKDIR_ONLY;
	options.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_DISABLE_PATHSPEC_MATCH
		| (has_folders || arguments->count ? GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS : 0);
	options.pathspec = to_paths(arguments, 0);
	git_status_list *list;
	check(git_status_list_new(&list, repository, &options));
	for (size_t i = 0; i < git_status_list_entrycount(list); i++) {
		const git_status_entry *entry = git_status_byindex(list, i);
		if (!(entry->status & GIT_STATUS_WT_NEW))
			continue;
		const char *path = entry->index_to_workdir->new_file.path;
		if (path[strlen(path) - 1] == '/')
			continue; // A folder that was not asked for, or a repository of its own.
		if (is_dry || !is_quiet)
			say(out, "%s %s\n", is_dry ? "Would remove" : "Removing", path);
		if (is_dry)
			continue;
		char *file;
		asprintf(&file, "%s%s", git_repository_workdir(repository), path);
		if (delete_file(file) < 0)
			fail(1, "warning: failed to remove %s", path);
		if (has_folders)
			delete_empty_folders(path);
	}
	return 0;
}
