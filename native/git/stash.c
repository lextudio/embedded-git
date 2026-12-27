// Changes that are put aside.
#include "git.h"
#include <ctype.h>

typedef struct { git_oid id; char *message; } entry_t;
typedef struct { size_t count, space; entry_t *values; } entries_t;

static int add_entry(size_t index, const char *message, const git_oid *id, void *data)
{
	entries_t *entries = data;
	if (entries->count == entries->space) {
		entries->space = entries->space * 2 + 8;
		entries->values = realloc(entries->values, entries->space * sizeof *entries->values);
	}
	entries->values[entries->count++] = (entry_t){ *id, strdup(message) };
	return 0;
}

static entries_t find_entries(void)
{
	entries_t entries = { 0 };
	check(git_stash_foreach(repository, add_entry, &entries));
	return entries;
}

/** An entry as the user names it: "stash@{1}", "1", or nothing for the newest. */
typedef struct { size_t index; char *name; git_oid id; } choice_t;

static choice_t choose(arguments_t *arguments)
{
	entries_t entries = find_entries();
	if (arguments->count > 1)
		fail(1, "Too many revisions specified: '%s' '%s'", arguments->values[0], arguments->values[1]);
	if (!arguments->count && !entries.count)
		fail(1, "No stash entries found.");
	char *name = arguments->count ? arguments->values[0] : "0";
	if (*name && strspn(name, "0123456789") == strlen(name))
		asprintf(&name, "refs/stash@{%s}", name);
	const char *number = !strncmp(name, "refs/stash@{", 12) ? name + 12 : !strncmp(name, "stash@{", 7) ? name + 7 : NULL;
	size_t digits = number ? strspn(number, "0123456789") : 0;
	if (!digits || digits > 9 || strcmp(number + digits, "}") || !entries.count)
		fail(1, "error: %s is not a valid reference", name);
	size_t index = strtoul(number, NULL, 10);
	if (index >= entries.count)
		fail(128, "fatal: log for '%.*s' only has %zu entries", (int)strcspn(name, "@"), name, entries.count);
	return (choice_t){ index, name, entries.values[index].id };
}

static int run_push_entry(arguments_t *arguments)
{
	git_stash_save_options options = GIT_STASH_SAVE_OPTIONS_INIT;
	if (take_flag(arguments, "-k") | take_flag(arguments, "--keep-index"))
		options.flags |= GIT_STASH_KEEP_INDEX;
	if (take_flag(arguments, "-u") | take_flag(arguments, "--include-untracked"))
		options.flags |= GIT_STASH_INCLUDE_UNTRACKED;
	if (take_flag(arguments, "-a") | take_flag(arguments, "--all"))
		options.flags |= GIT_STASH_INCLUDE_UNTRACKED | GIT_STASH_INCLUDE_IGNORED;
	char *message = take_value(arguments, "-m");
	if (!message)
		message = take_value(arguments, "--message");
	end_options(arguments);
	if (arguments->count) // libgit2 would put aside the changes of these paths, and take back those of all.
		fail(129, "error: this git puts all changes aside, not those of single paths");
	if (!find_head())
		fail(1, "You do not have the initial commit yet");
	options.message = message && *message ? message : NULL;
	git_signature *signature;
	if (git_signature_default(&signature, repository) < 0) // Nobody else sees it.
		check(git_signature_now(&signature, "git", "git@stash"));
	options.stasher = signature;
	git_oid id;
	int result = git_stash_save_with_opts(&id, repository, &options);
	if (result == GIT_ENOTFOUND) {
		if (!is_quiet)
			say(out, "No local changes to save\n");
		return 0;
	}
	check(result);
	check(git_repository_state_cleanup(repository)); // A merge that was going on is in the entry.
	if (!is_quiet)
		say(out, "Saved working directory and index state %s\n", find_entries().values[0].message);
	return 0;
}

static int run_list(arguments_t *arguments)
{
	end_options(arguments);
	if (arguments->count)
		fail(129, "usage: git stash list");
	entries_t entries = find_entries();
	for (size_t i = 0; i < entries.count; i++)
		say(out, "stash@{%zu}: %s\n", i, entries.values[i].message);
	return 0;
}

static int run_show_entry(arguments_t *arguments)
{
	int has_names = take_flag(arguments, "--name-only") ? 1 : take_flag(arguments, "--name-status") ? 2 : 0;
	int has_patch = take_flag(arguments, "-p") | take_flag(arguments, "--patch");
	int has_untracked = take_flag(arguments, "-u") | take_flag(arguments, "--include-untracked");
	take_flag(arguments, "--stat");
	end_options(arguments);
	choice_t choice = choose(arguments);
	git_commit *commit, *part;
	git_tree *before, *after;
	git_diff *diff, *more;
	check(git_commit_lookup(&commit, repository, &choice.id));
	check(git_commit_parent(&part, commit, 0));
	check(git_commit_tree(&before, part));
	check(git_commit_tree(&after, commit));
	check(git_diff_tree_to_tree(&diff, repository, before, after, NULL));
	if (has_untracked && git_commit_parentcount(commit) > 2) {
		check(git_commit_parent(&part, commit, 2));
		check(git_commit_tree(&after, part));
		check(git_diff_tree_to_tree(&more, repository, NULL, after, NULL));
		check(git_diff_merge(diff, more));
	}
	print_diff(diff, !has_patch, has_names);
	return 0;
}

// ---- Taking back

typedef struct { git_stash_apply_progress_t step; int count; char *paths[100]; } obstacles_t;

static int on_step(git_stash_apply_progress_t step, void *data)
{
	((obstacles_t *)data)->step = step;
	return 0;
}

static int on_obstacle(git_checkout_notify_t why, const char *path, const git_diff_file *a, const git_diff_file *b, const git_diff_file *c, void *data)
{
	obstacles_t *obstacles = data;
	if (obstacles->count < 100)
		obstacles->paths[obstacles->count++] = strdup(path);
	return 0;
}

/** Gives 1, and says why, if the entry has to stay. */
static int apply(size_t index, int has_index)
{
	obstacles_t obstacles = { 0 };
	git_stash_apply_options options = GIT_STASH_APPLY_OPTIONS_INIT;
	init_checkout(&options.checkout_options, GIT_CHECKOUT_SAFE);
	options.checkout_options.notify_flags = GIT_CHECKOUT_NOTIFY_CONFLICT;
	options.checkout_options.notify_cb = on_obstacle;
	options.checkout_options.notify_payload = &obstacles;
	options.progress_cb = on_step;
	options.progress_payload = &obstacles;
	options.flags = has_index ? GIT_STASH_APPLY_REINSTATE_INDEX : 0;
	int result = git_stash_apply(repository, index, &options), code = result < 0;
	if (result == GIT_EUNCOMMITTED)
		say(err, "error: there are staged changes. Commit or unstage them first.\n");
	else if (result == GIT_ECONFLICT && obstacles.step == GIT_STASH_APPLY_PROGRESS_ANALYZE_INDEX) {
		say(err, "error: conflicts in index. Try without --index.\n");
		return 1;
	} else if (result == GIT_ECONFLICT && obstacles.step == GIT_STASH_APPLY_PROGRESS_CHECKOUT_UNTRACKED) {
		for (int i = 0; i < obstacles.count; i++)
			say(err, "%s already exists, no checkout\n", obstacles.paths[i]);
		say(err, "error: could not restore untracked files from stash\n");
	} else if (result == GIT_ECONFLICT) {
		say(err, "error: Your local changes to the following files would be overwritten by merge:\n");
		for (int i = 0; i < obstacles.count; i++)
			say(err, "\t%s\n", obstacles.paths[i]);
		say(err, "Please commit your changes or stash them before you merge.\nAborting\n");
	} else
		check(result);
	git_index *files;
	check(git_repository_index(&files, repository));
	if (!code && git_index_has_conflicts(files)) {
		code = 1;
		print_conflicts(files, "Updated upstream", "Stashed changes");
		if (has_index)
			say(err, "Index was not unstashed.\n");
	}
	if (!is_quiet)
		run_status(&(arguments_t){ 0 });
	return code;
}

static int drop(choice_t choice)
{
	check(git_stash_drop(repository, choice.index));
	if (!is_quiet)
		say(out, "Dropped %s (%s)\n", choice.name, git_oid_tostr_s(&choice.id));
	return 0;
}

static int take_back(arguments_t *arguments, int is_pop)
{
	int has_index = take_flag(arguments, "--index");
	end_options(arguments);
	choice_t choice = choose(arguments);
	int code = apply(choice.index, has_index);
	if (is_pop && !code)
		drop(choice);
	else if (is_pop) // git_stash_pop would drop it with a conflict in the files.
		say(out, "The stash entry is kept in case you need it again.\n");
	return code;
}

static int run_clear(arguments_t *arguments)
{
	end_options(arguments);
	if (arguments->count)
		fail(1, "error: git stash clear with arguments is unimplemented");
	git_reference *stash;
	int result = git_reference_lookup(&stash, repository, "refs/stash");
	if (result == GIT_ENOTFOUND)
		return 0;
	check(result);
	check(git_reference_delete(stash));
	return check(git_reflog_delete(repository, "refs/stash"));
}

int run_stash(arguments_t *arguments)
{
	if (git_repository_is_bare(repository))
		fail(128, "fatal: this operation must be run in a work tree");
	const char *action = "push";
	if (arguments->separator > 0 && arguments->values[0][0] != '-') {
		action = arguments->values[0];
		arguments->values++;
		arguments->count--;
		arguments->separator--;
	}
	if (!strcmp(action, "push"))
		return run_push_entry(arguments);
	if (!strcmp(action, "list"))
		return run_list(arguments);
	if (!strcmp(action, "show"))
		return run_show_entry(arguments);
	if (!strcmp(action, "apply") || !strcmp(action, "pop"))
		return take_back(arguments, !strcmp(action, "pop"));
	if (!strcmp(action, "drop")) {
		end_options(arguments);
		return drop(choose(arguments));
	}
	if (!strcmp(action, "clear"))
		return run_clear(arguments);
	fail(129, "error: git stash has only push, list, show, pop, apply, drop and clear here, not '%s'", action);
}
