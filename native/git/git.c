// The program `git`: what an IDE and a user of its terminal need of it, on libgit2. Options and output are those of the real one.
// It runs once for each command, in the same memory.
#include "git.h"
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#include <git2/sys/index.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

int is_terminal, is_quiet, run_number;
git_repository *repository;
/** Where the command runs, with "/", and the folder of .gitconfig, or NULL. */
static char *folder;
static const char *home;
static jmp_buf end;

// ---- Errors

void fail(int code, const char *format, ...)
{
	va_list values;
	flush(out);
	va_start(values, format);
	say_values(err, format, values);
	va_end(values);
	put_char(err, '\n');
	longjmp(end, code);
}

int check(int result)
{
	if (result < 0) {
		const git_error *error = git_error_last();
		fail(128, "fatal: %s", error && error->message ? error->message : "it failed for an unknown reason");
	}
	return result;
}

// ---- Arguments

static void take(arguments_t *arguments, int place, int count)
{
	memmove(arguments->values + place, arguments->values + place + count, (arguments->count - place - count) * sizeof *arguments->values);
	arguments->count -= count;
	arguments->separator -= count;
}

int take_flag(arguments_t *arguments, const char *name)
{
	int found = 0;
	for (int i = 0; i < arguments->separator; i++) {
		if (!strcmp(arguments->values[i], name)) {
			take(arguments, i--, 1);
			found = 1;
		}
	}
	return found;
}

char *take_value(arguments_t *arguments, const char *name)
{
	size_t length = strlen(name);
	for (int i = 0; i < arguments->separator; i++) {
		char *argument = arguments->values[i];
		if (!strncmp(argument, name, length) && argument[length] == '=' && name[1] == '-') {
			take(arguments, i, 1);
			return argument + length + 1;
		}
		if (strcmp(argument, name))
			continue;
		if (i + 1 >= arguments->separator)
			fail(129, "error: option `%s' requires a value", name);
		char *value = arguments->values[i + 1];
		take(arguments, i, 2);
		return value;
	}
	return NULL;
}

int end_options(arguments_t *arguments)
{
	for (int i = 0; i < arguments->separator; i++) {
		if (arguments->values[i][0] == '-' && arguments->values[i][1])
			fail(129, "error: option `%s' is not known here", arguments->values[i]);
	}
	if (arguments->separator == arguments->count)
		return -1;
	int separator = arguments->separator;
	take(arguments, separator, 1);
	return arguments->separator = separator;
}

#ifdef _WIN32
static int is_same_path(const char *a, const char *b, size_t length) { return !strncasecmp(a, b, length); }
static int is_full(const char *path) { return path[0] && path[1] == ':'; }
#else
static int is_same_path(const char *a, const char *b, size_t length) { return !strncmp(a, b, length); }
static int is_full(const char *path) { return *path == '/'; }
#endif

char *to_full_path(const char *path)
{
	char full[8192], *parts[512];
	if (is_full(path))
		snprintf(full, sizeof full, "%s", path);
	else
		snprintf(full, sizeof full, "%s/%s", folder, path);
#ifdef _WIN32
	for (char *letter = full; *letter; letter++)
		*letter = *letter == '\\' ? '/' : *letter;
#endif
	int count = 0;
	for (char *state, *part = strtok_r(full, "/", &state); part; part = strtok_r(NULL, "/", &state)) {
		if (!strcmp(part, ".."))
			count -= count > 0;
		else if (strcmp(part, ".") && count < 512)
			parts[count++] = part;
	}
	char *result = calloc(1, sizeof full + 2), *at = result;
	for (int i = 0; i < count; i++)
		at += sprintf(at, "%s%s", i || full[0] == '/' ? "/" : "", parts[i]);
	return result;
}

char *to_repository_path(const char *path)
{
	const char *root = git_repository_workdir(repository);
	if (!root)
		fail(128, "fatal: this operation must be run in a work tree");
	char *result = to_full_path(path);
	size_t length = strlen(root); // It ends with "/".
	if (is_same_path(result, root, length))
		return result + length;
	if (strlen(result) == length - 1 && is_same_path(result, root, length - 1))
		return strdup("");
	fail(128, "fatal: %s: '%s' is outside repository at '%.*s'", path, path, (int)length - 1, root);
}

git_strarray to_paths(arguments_t *arguments, int first)
{
	git_strarray paths = { calloc(arguments->count + 1, sizeof(char *)), 0 };
	for (int i = first; i < arguments->count; i++) {
		char *path = to_repository_path(arguments->values[i]);
		if (!*path) { // The whole working tree.
			paths.count = 0;
			return paths;
		}
		paths.strings[paths.count++] = path;
	}
	return paths;
}

git_object *find_object(const char *revision, git_object_t type)
{
	git_object *object, *result;
	if (git_revparse_single(&object, repository, revision) < 0)
		fail(128, "fatal: ambiguous argument '%s': unknown revision or path not in the working tree.", revision);
	if (type == GIT_OBJECT_ANY)
		return object;
	check(git_object_peel(&result, object, type));
	git_object_free(object);
	return result;
}

git_commit *find_head(void)
{
	git_reference *head;
	git_commit *commit;
	int result = git_repository_head(&head, repository);
	if (result == GIT_EUNBORNBRANCH || result == GIT_ENOTFOUND)
		return NULL;
	check(result);
	check(git_reference_peel((git_object **)&commit, head, GIT_OBJECT_COMMIT));
	git_reference_free(head);
	return commit;
}

const char *short_id(const git_oid *id)
{
	static char texts[4][GIT_OID_MAX_HEXSIZE + 1];
	static int next;
	char *text = texts[next++ % 4];
	return git_oid_tostr(text, 8, id);
}

// ---- The index

static git_index *open_index(void)
{
	git_index *index;
	check(git_repository_index(&index, repository));
	return index;
}

/** The path, or something below it, also in conflict. */
static int is_in_index(git_index *index, const char *path)
{
	size_t at, length = strlen(path);
	if (git_index_find_prefix(&at, index, path) < 0)
		return 0;
	for (; at < git_index_entrycount(index); at++) {
		const char *found = git_index_get_byindex(index, at)->path;
		if (strncmp(found, path, length))
			return 0;
		if (!found[length] || found[length] == '/')
			return 1;
	}
	return 0;
}

static int count_match(const char *path, const char *pattern, void *count)
{
	++*(int *)count;
	return 0;
}

/** An entry without content: the file is wanted, but not yet for the next commit. */
static void add_intent(git_index *index, const char *path)
{
	if (git_index_get_bypath(index, path, 0))
		return;
	git_index_entry entry = { .path = path, .mode = GIT_FILEMODE_BLOB, .flags = GIT_INDEX_ENTRY_EXTENDED, .flags_extended = GIT_INDEX_ENTRY_INTENT_TO_ADD };
	check(git_blob_create_from_buffer(&entry.id, repository, "", 0));
	check(git_index_add(index, &entry));
}

static int run_add(arguments_t *arguments)
{
	int all = take_flag(arguments, "-A") | take_flag(arguments, "--all"), update = take_flag(arguments, "-u") | take_flag(arguments, "--update");
	int intent = take_flag(arguments, "-N") | take_flag(arguments, "--intent-to-add"), force = take_flag(arguments, "-f") | take_flag(arguments, "--force");
	take_input_paths(arguments);
	end_options(arguments);
	if (!arguments->count && !all && !update) {
		say(err, "Nothing specified, nothing added.\n");
		return 0;
	}
	git_index *index = open_index();
	if (!arguments->count) {
		check(update ? git_index_update_all(index, NULL, NULL, NULL) : git_index_add_all(index, NULL, 0, NULL, NULL));
	}
	git_strarray literal = { calloc(arguments->count + 1, sizeof(char *)), 0 };
	for (int i = 0; i < arguments->count; i++) {
		char *path = to_repository_path(arguments->values[i]);
		const char *file = to_full_path(arguments->values[i]);
		int is_there = exists(file), is_ignored = 0;
		if (is_there && *path && !force && !git_index_get_bypath(index, path, 0))
			check(git_ignore_path_is_ignored(&is_ignored, repository, path));
		if (is_ignored)
			fail(1, "The following paths are ignored by one of your .gitignore files:\n%s", path);
		if (intent && is_file(file)) {
			add_intent(index, path);
			continue;
		}
		if (is_literal && *path) {
			if (!is_there && !is_in_index(index, path))
				fail(128, "fatal: pathspec '%s' did not match any files", arguments->values[i]);
			literal.strings[literal.count++] = path;
			continue;
		}
		git_strarray paths = { &path, *path ? 1 : 0 };
		int count = 0;
		check(update ? git_index_update_all(index, &paths, count_match, &count)
			: git_index_add_all(index, &paths, force ? GIT_INDEX_ADD_FORCE : GIT_INDEX_ADD_DEFAULT, count_match, &count));
		if (!count && !is_there && !git_index_get_bypath(index, path, 0))
			fail(128, "fatal: pathspec '%s' did not match any files", arguments->values[i]);
	}
	if (literal.count) // All at once, as each look goes through all files.
		check(update ? git_index_update_all(index, &literal, NULL, NULL)
			: git_index_add_all(index, &literal, GIT_INDEX_ADD_DISABLE_PATHSPEC_MATCH | (force ? GIT_INDEX_ADD_FORCE : 0), NULL, NULL));
	check(git_index_write(index));
	return 0;
}

static int run_rm(arguments_t *arguments)
{
	int cached = take_flag(arguments, "--cached"), recursive = take_flag(arguments, "-r"), force = take_flag(arguments, "-f") | take_flag(arguments, "--force");
	take_input_paths(arguments);
	end_options(arguments);
	if (!arguments->count)
		fail(128, "fatal: No pathspec was given. Which files should I remove?");
	git_index *index = open_index();
	char **removed = NULL;
	size_t count = 0, space = 0;
	for (int i = 0; i < arguments->count; i++) {
		char *path = to_repository_path(arguments->values[i]);
		size_t length = strlen(path), before = count;
		for (size_t n = 0; n < git_index_entrycount(index); n++) {
			const git_index_entry *entry = git_index_get_byindex(index, n);
			int is_below = !length || (!strncmp(entry->path, path, length) && entry->path[length] == '/');
			if (!is_below && strcmp(entry->path, path))
				continue;
			if (is_below && !recursive)
				fail(128, "fatal: not removing '%s' recursively without -r", arguments->values[i]);
			if (count > before && !strcmp(removed[count - 1], entry->path))
				continue; // Another side of a conflict.
			unsigned status = 0;
			git_status_file(&status, repository, entry->path);
			if (!force && !cached && status & (GIT_STATUS_WT_MODIFIED | GIT_STATUS_WT_TYPECHANGE))
				fail(1, "error: the following file has local modifications:\n    %s\n(use --cached to keep the file, or -f to force removal)", entry->path);
			if (!force && !cached && status & (GIT_STATUS_INDEX_NEW | GIT_STATUS_INDEX_MODIFIED))
				fail(1, "error: the following file has changes staged in the index:\n    %s\n(use --cached to keep the file, or -f to force removal)", entry->path);
			if (count == space)
				removed = realloc(removed, (space = space * 2 + 100) * sizeof *removed);
			removed[count++] = strdup(entry->path);
		}
		if (count == before)
			fail(128, "fatal: pathspec '%s' did not match any files", arguments->values[i]);
	}
	for (size_t i = 0; i < count; i++) {
		check(git_index_remove_bypath(index, removed[i]));
		if (!is_quiet)
			say(out, "rm '%s'\n", removed[i]);
		if (cached)
			continue;
		char file[4200];
		snprintf(file, sizeof file, "%s%s", git_repository_workdir(repository), removed[i]);
		delete_file(file);
		delete_empty_folders(removed[i]);
	}
	check(git_index_write(index));
	return 0;
}

void end_operation(void)
{
	char *file;
	check(git_repository_state_cleanup(repository));
	asprintf(&file, "%sSQUASH_MSG", git_repository_path(repository));
	delete_file(file);
}

static int run_reset(arguments_t *arguments)
{
	int soft = take_flag(arguments, "--soft"), hard = take_flag(arguments, "--hard");
	take_flag(arguments, "--mixed");
	take_input_paths(arguments);
	int separator = end_options(arguments), first = 0;
	const char *revision = "HEAD";
	if (separator != 0 && arguments->count) {
		git_object *object;
		if (separator > 0 || !git_revparse_single(&object, repository, arguments->values[0])) {
			revision = arguments->values[0];
			first = 1;
		}
	}
	git_commit *head = find_head();
	if (first < arguments->count) {
		if (soft || hard)
			fail(128, "fatal: Cannot do %s reset with paths.", soft ? "soft" : "hard");
		git_strarray paths = to_paths(arguments, first);
		reset_paths(!first && !head ? NULL : (git_commit *)find_object(revision, GIT_OBJECT_COMMIT), paths);
		return 0;
	}
	if (!head) { // Before the first commit there is only the index.
		git_index *index = open_index();
		if (!soft) {
			check(git_index_clear(index));
			check(git_index_write(index));
		}
		return 0;
	}
	git_checkout_options options;
	init_checkout(&options, GIT_CHECKOUT_FORCE);
	git_commit *target = (git_commit *)find_object(revision, GIT_OBJECT_COMMIT);
	check(git_reset(repository, (git_object *)target, soft ? GIT_RESET_SOFT : hard ? GIT_RESET_HARD : GIT_RESET_MIXED, &options));
	if (!soft)
		end_operation();
	if (hard && !is_quiet)
		say(out, "HEAD is now at %s %s\n", short_id(git_commit_id(target)), git_commit_summary(target));
	return 0;
}

/** The files as a commit has them, or the index if there is none. */
static void check_out_paths(const char *revision, git_strarray paths, int to_index, int to_files)
{
	if (to_index && !to_files) {
		reset_paths(revision || find_head() ? (git_commit *)find_object(revision ? revision : "HEAD", GIT_OBJECT_COMMIT) : NULL, paths);
		return;
	}
	git_index *index = open_index();
	git_tree *tree = revision ? (git_tree *)find_object(revision, GIT_OBJECT_TREE) : NULL;
	for (size_t i = 0; i < paths.count; i++) {
		git_tree_entry *entry;
		size_t length = strlen(paths.strings[i]);
		int is_known = !length || (tree && !git_tree_entry_bypath(&entry, tree, paths.strings[i]));
		for (size_t n = 0; !is_known && !tree && n < git_index_entrycount(index); n++) {
			const char *path = git_index_get_byindex(index, n)->path;
			is_known = !strncmp(path, paths.strings[i], length) && (!path[length] || path[length] == '/');
		}
		if (!is_known)
			fail(1, "error: pathspec '%s' did not match any file(s) known to git", paths.strings[i]);
	}
	git_checkout_options options;
	init_checkout(&options, GIT_CHECKOUT_FORCE | (revision && !to_index ? GIT_CHECKOUT_DONT_UPDATE_INDEX : 0) | (is_literal ? GIT_CHECKOUT_DISABLE_PATHSPEC_MATCH : 0));
	options.paths = paths;
	check(revision ? git_checkout_tree(repository, find_object(revision, GIT_OBJECT_COMMIT), &options) : git_checkout_index(repository, NULL, &options));
}

static int run_restore(arguments_t *arguments)
{
	int staged = take_flag(arguments, "--staged") | take_flag(arguments, "-S"), files = take_flag(arguments, "--worktree") | take_flag(arguments, "-W");
	char *source = take_value(arguments, "--source");
	if (!source)
		source = take_value(arguments, "-s");
	end_options(arguments);
	if (!arguments->count)
		fail(128, "fatal: you must specify path(s) to restore");
	check_out_paths(!source && staged && files ? "HEAD" : source, to_paths(arguments, 0), staged, files || !staged);
	return 0;
}

// ---- Commits

git_signature *find_signature(void)
{
	git_signature *signature;
	if (git_signature_default(&signature, repository) < 0)
		fail(128, "Git does not know who you are. Tell it once:\n\n  git config --global user.name \"Your Name\"\n  git config --global user.email \"you@example.com\"\n");
	return signature;
}

static int add_parent(const git_oid *id, void *parents)
{
	git_commit **next = parents;
	while (*next)
		next++;
	if (next - (git_commit **)parents < 15)
		check(git_commit_lookup(next, repository, id));
	return 0;
}

static int run_commit(arguments_t *arguments)
{
	int all = take_flag(arguments, "-a") | take_flag(arguments, "--all"), amend = take_flag(arguments, "--amend"), empty = take_flag(arguments, "--allow-empty");
	take_flag(arguments, "--no-edit");
	char *message = NULL, *part, *file = take_value(arguments, "-F");
	if (!file)
		file = take_value(arguments, "--file");
	while ((part = take_value(arguments, "-m")) || (part = take_value(arguments, "--message"))) {
		char *longer;
		asprintf(&longer, "%s%s%s", message ? message : "", message ? "\n\n" : "", part);
		message = longer;
	}
	if (file && message)
		fail(128, "fatal: options '-m' and '-F' cannot be used together");
	size_t length;
	if (file)
		message = strcmp(file, "-") ? read_file(to_full_path(file), &length) : read_input(&length);
	end_options(arguments);
	if (arguments->count)
		fail(129, "error: this git commits what is staged, not single paths: use git add first");
	git_index *index = open_index();
	if (all) {
		check(git_index_update_all(index, NULL, NULL, NULL));
		check(git_index_write(index));
	}
	if (git_index_has_conflicts(index))
		fail(128, "error: Committing is not possible because you have unmerged files.\nFix them up in the work tree, and then use 'git add <file>'.");

	git_commit *parents[16] = { find_head() };
	git_buf prepared = GIT_BUF_INIT;
	if (amend && !parents[0])
		fail(128, "fatal: You have nothing to amend.");
	if (amend && git_repository_state(repository) == GIT_REPOSITORY_STATE_MERGE)
		fail(128, "fatal: You are in the middle of a merge -- cannot amend.");
	if (!amend)
		git_repository_mergehead_foreach(repository, add_parent, parents);
	int count = 0;
	while (parents[count])
		count++;
	if (!message && amend)
		message = strdup(git_commit_message(parents[0]));
	if (!message && count > 1 && !git_repository_message(&prepared, repository))
		message = prepared.ptr;
	if (!message) {
		asprintf(&file, "%sSQUASH_MSG", git_repository_path(repository));
		if (exists(file))
			message = read_file(file, &length);
	}
	if (!message)
		fail(1, "error: there is no editor for the message: use git commit -m \"...\"");
	git_buf clean = GIT_BUF_INIT;
	check(git_message_prettify(&clean, message, 0, '#'));
	if (!clean.size)
		fail(1, "Aborting commit due to empty commit message.");

	// A file that is only intended is not in the commit.
	for (size_t i = git_index_entrycount(index); i-- > 0;) {
		const git_index_entry *entry = git_index_get_byindex(index, i);
		if (entry->flags_extended & GIT_INDEX_ENTRY_INTENT_TO_ADD)
			check(git_index_remove(index, entry->path, 0));
	}
	git_oid tree_id, id;
	git_tree *tree, *before = NULL;
	check(git_index_write_tree(&tree_id, index));
	check(git_index_read(index, 1));
	check(git_tree_lookup(&tree, repository, &tree_id));
	if (parents[0])
		check(git_commit_tree(&before, parents[0]));
	if (!amend && !empty && count < 2 && (before ? git_oid_equal(git_tree_id(before), &tree_id) : !git_tree_entrycount(tree))) {
		run_status(&(arguments_t){ 0 });
		return 1;
	}
	git_signature *signature = find_signature();
	if (amend) {
		check(git_commit_amend(&id, parents[0], "HEAD", NULL, signature, NULL, clean.ptr, tree));
		git_commit *first = NULL;
		git_commit_parent(&first, parents[0], 0);
		before = NULL;
		if (first)
			check(git_commit_tree(&before, first));
	} else
		check(git_commit_create(&id, repository, "HEAD", signature, signature, NULL, clean.ptr, tree, count, (const git_commit **)parents));
	end_operation();
	if (is_quiet)
		return 0;
	git_reference *head;
	check(git_repository_head(&head, repository));
	say(out, "[%s%s %s] %.*s\n", git_repository_head_detached(repository) ? "detached HEAD" : git_reference_shorthand(head),
		parents[0] ? "" : " (root-commit)", short_id(&id), (int)strcspn(clean.ptr, "\n"), clean.ptr);
	git_diff *diff;
	check(git_diff_tree_to_tree(&diff, repository, before, tree, NULL));
	print_summary(diff);
	return 0;
}

// ---- Branches

static int run_branch(arguments_t *arguments)
{
	int remotes = take_flag(arguments, "-r") | take_flag(arguments, "--remotes"), all = take_flag(arguments, "-a") | take_flag(arguments, "--all");
	int verbose = take_flag(arguments, "-v"), force = take_flag(arguments, "-f") | take_flag(arguments, "--force");
	if (take_flag(arguments, "--show-current")) {
		git_reference *head;
		if (!git_repository_head_detached(repository) && !git_reference_lookup(&head, repository, "HEAD"))
			say(out, "%s\n", git_reference_symbolic_target(head) + strlen("refs/heads/"));
		return 0;
	}
	int force_delete = take_flag(arguments, "-D"), is_delete = take_flag(arguments, "-d") | take_flag(arguments, "--delete") | force_delete;
	int is_move = take_flag(arguments, "-m") | take_flag(arguments, "--move");
	take_flag(arguments, "--list");
	take_flag(arguments, "--no-track"); // Only checkout and switch let a new branch follow another one.
	end_options(arguments);
	git_reference *branch, *head = NULL;
	git_repository_head(&head, repository);
	if (is_delete) {
		for (int i = 0; i < arguments->count; i++) {
			const char *name = arguments->values[i];
			if (git_branch_lookup(&branch, repository, name, remotes ? GIT_BRANCH_REMOTE : GIT_BRANCH_LOCAL) < 0)
				fail(1, "error: branch '%s' not found", name);
			if (git_branch_is_checked_out(branch))
				fail(1, "error: cannot delete branch '%s' used by worktree at '%s'", name, git_repository_workdir(repository));
			const git_oid *id = git_reference_target(branch);
			git_reference *upstream;
			const git_oid *base = !git_branch_upstream(&upstream, branch) ? git_reference_target(upstream) : head ? git_reference_target(head) : NULL;
			if (!force_delete && !remotes && !(base && (git_oid_equal(base, id) || git_graph_descendant_of(repository, base, id) == 1)))
				fail(1, "error: the branch '%s' is not fully merged\nIf you are sure you want to delete it, run 'git branch -D %s'", name, name);
			const char *shown = short_id(id);
			check(git_branch_delete(branch));
			say(out, "Deleted branch %s (was %s).\n", name, shown);
		}
		return 0;
	}
	if (is_move) {
		if (arguments->count < 1 || arguments->count > 2)
			fail(129, "usage: git branch -m [<old>] <new>");
		if (arguments->count == 1 && git_repository_head_detached(repository))
			fail(128, "fatal: cannot rename the current branch while not on any");
		check(arguments->count == 1 ? git_reference_dup(&branch, head) : git_branch_lookup(&branch, repository, arguments->values[0], GIT_BRANCH_LOCAL));
		git_reference *renamed;
		check(git_branch_move(&renamed, branch, arguments->values[arguments->count - 1], force));
		return 0;
	}
	if (arguments->count) {
		if (arguments->count > 2)
			fail(129, "usage: git branch <name> [<start>]");
		git_commit *start = (git_commit *)find_object(arguments->count > 1 ? arguments->values[1] : "HEAD", GIT_OBJECT_COMMIT);
		check(git_branch_create(&branch, repository, arguments->values[0], start, force));
		return 0;
	}
	if (git_repository_head_detached(repository) == 1 && !remotes)
		say(out, "* (HEAD detached at %s)\n", short_id(git_reference_target(head)));
	git_branch_iterator *branches;
	git_branch_t kind;
	check(git_branch_iterator_new(&branches, repository, all ? GIT_BRANCH_ALL : remotes ? GIT_BRANCH_REMOTE : GIT_BRANCH_LOCAL));
	while (!git_branch_next(&branch, &kind, branches)) {
		int is_current = git_branch_is_head(branch) == 1;
		say(out, "%s %s%s%s%s", is_current ? "*" : " ", is_terminal ? is_current ? "\x1b[32m" : kind == GIT_BRANCH_REMOTE ? "\x1b[31m" : "" : "",
			all && kind == GIT_BRANCH_REMOTE ? "remotes/" : "", git_reference_shorthand(branch), is_terminal ? "\x1b[0m" : "");
		if (git_reference_type(branch) == GIT_REFERENCE_SYMBOLIC)
			say(out, " -> %s", git_reference_symbolic_target(branch) + strlen("refs/remotes/"));
		else if (verbose) {
			git_commit *commit;
			check(git_commit_lookup(&commit, repository, git_reference_target(branch)));
			say(out, " %s %s", short_id(git_commit_id(commit)), git_commit_summary(commit));
		}
		put_char(out, '\n');
	}
	return 0;
}

void check_out_commit(git_commit *commit)
{
	git_checkout_options options;
	init_checkout(&options, GIT_CHECKOUT_SAFE | GIT_CHECKOUT_RECREATE_MISSING);
	int result = git_checkout_tree(repository, (git_object *)commit, &options);
	if (result == GIT_ECONFLICT)
		fail(1, "error: Your local changes to files would be overwritten by checkout.\nPlease commit your changes before you switch branches.\nAborting");
	check(result);
}

static int switch_to(const char *name, const char *start, int is_new, int may_detach)
{
	git_reference *branch = NULL, *remote = NULL;
	git_commit *commit;
	if (is_new) {
		git_commit *head = find_head();
		if (!start && !head) { // The first commit goes there.
			char full[600];
			snprintf(full, sizeof full, "refs/heads/%s", name);
			check(git_repository_set_head(repository, full));
			NOTE("Switched to a new branch '%s'\n", name);
			return 0;
		}
		commit = start ? (git_commit *)find_object(start, GIT_OBJECT_COMMIT) : head;
		if (!git_branch_lookup(&branch, repository, name, GIT_BRANCH_LOCAL))
			fail(128, "fatal: a branch named '%s' already exists", name);
		if (start)
			check_out_commit(commit);
		check(git_branch_create(&branch, repository, name, commit, 0));
		if (start && !strncmp(start, "refs/remotes/", 13))
			start += 13;
		if (start && !git_branch_lookup(&remote, repository, start, GIT_BRANCH_REMOTE))
			check(git_branch_set_upstream(branch, start));
	} else if (!git_branch_lookup(&branch, repository, name, GIT_BRANCH_LOCAL)) {
		if (git_branch_is_head(branch) == 1) {
			NOTE("Already on '%s'\n", name);
			return 0;
		}
		check(git_reference_peel((git_object **)&commit, branch, GIT_OBJECT_COMMIT));
		check_out_commit(commit);
	} else {
		char at_origin[600];
		snprintf(at_origin, sizeof at_origin, "origin/%s", name);
		if (!git_branch_lookup(&remote, repository, at_origin, GIT_BRANCH_REMOTE)) {
			check(git_reference_peel((git_object **)&commit, remote, GIT_OBJECT_COMMIT));
			check_out_commit(commit);
			check(git_branch_create(&branch, repository, name, commit, 0));
			check(git_branch_set_upstream(branch, at_origin));
			say(out, "branch '%s' set up to track '%s'.\n", name, at_origin);
			is_new = 1;
		} else {
			git_object *object;
			if (git_revparse_single(&object, repository, name) < 0)
				fail(1, "error: pathspec '%s' did not match any file(s) known to git", name);
			if (!may_detach)
				fail(128, "fatal: a branch is expected, got '%s'\nIf you want to detach HEAD at the commit, try again with the --detach option.", name);
			check(git_object_peel((git_object **)&commit, object, GIT_OBJECT_COMMIT));
			check_out_commit(commit);
			check(git_repository_set_head_detached(repository, git_commit_id(commit)));
			NOTE("HEAD is now at %s %s\n", short_id(git_commit_id(commit)), git_commit_summary(commit));
			return 0;
		}
	}
	check(git_repository_set_head(repository, git_reference_name(branch)));
	NOTE("Switched to %s '%s'\n", is_new ? "a new branch" : "branch", name);
	return 0;
}

static int run_switch(arguments_t *arguments)
{
	char *name = take_value(arguments, "-c");
	if (!name)
		name = take_value(arguments, "--create");
	int detach = take_flag(arguments, "--detach") | take_flag(arguments, "-d");
	end_options(arguments);
	if (arguments->count != (name ? arguments->count > 0 : 1))
		fail(128, "fatal: %s", name ? "only one reference expected" : "missing branch or commit argument");
	return name ? switch_to(name, arguments->count ? arguments->values[0] : NULL, 1, 0) : switch_to(arguments->values[0], NULL, 0, detach);
}

static int run_checkout(arguments_t *arguments)
{
	char *name = take_value(arguments, "-b");
	int ours = take_flag(arguments, "--ours"), theirs = take_flag(arguments, "--theirs");
	take_flag(arguments, "--track"); // As always with the branch of a remote.
	take_flag(arguments, "--detach");
	take_input_paths(arguments);
	int separator = end_options(arguments);
	if (name)
		return switch_to(name, arguments->count ? arguments->values[0] : NULL, 1, 0);
	if (ours || theirs) {
		if ((ours && theirs) || separator > 0 || !arguments->count)
			fail(128, "fatal: --ours and --theirs need paths, and no commit");
		take_side(to_paths(arguments, 0), ours);
		return 0;
	}
	if (!arguments->count)
		return 0;
	git_object *object;
	int has_revision = separator > 0 || (separator < 0 && !git_revparse_single(&object, repository, arguments->values[0]));
	if (separator < 0 && !has_revision && arguments->count == 1) {
		git_reference *branch;
		char at_origin[600];
		snprintf(at_origin, sizeof at_origin, "origin/%s", arguments->values[0]);
		has_revision = !git_branch_lookup(&branch, repository, at_origin, GIT_BRANCH_REMOTE);
	}
	if (has_revision && arguments->count == 1)
		return switch_to(arguments->values[0], NULL, 0, 1);
	check_out_paths(has_revision ? arguments->values[0] : NULL, to_paths(arguments, has_revision), has_revision, 1);
	return 0;
}

// ---- The rest

static int print_setting(const git_config_entry *entry, void *_)
{
	say(out, "%s=%s\n", entry->name, entry->value ? entry->value : "");
	return 0;
}

static int found_count;

static int print_found(const git_config_entry *entry, void *is_z)
{
	found_count++;
	put_text(out, entry->name);
	if (entry->value)
		say(out, "%s%s", is_z ? "\n" : " ", entry->value);
	put_char(out, is_z ? 0 : '\n');
	return 0;
}

static int run_config(arguments_t *arguments)
{
	char *file_name = take_value(arguments, "-f"), *pattern = take_value(arguments, "--get-regexp"), end = take_flag(arguments, "-z") | take_flag(arguments, "--null") ? 0 : '\n';
	if (!file_name)
		file_name = take_value(arguments, "--file");
	int global = take_flag(arguments, "--global"), local = take_flag(arguments, "--local"), unset = take_flag(arguments, "--unset");
	int list = take_flag(arguments, "-l") | take_flag(arguments, "--list");
	take_flag(arguments, "--get");
	end_options(arguments);
	git_config *config;
	if (file_name) {
		const char *full = to_full_path(file_name);
		if (!is_file(full) && arguments->count < 2)
			return 1;
		check(git_config_open_ondisk(&config, full));
	} else if (global) {
		git_buf found = GIT_BUF_INIT;
		char file[4200];
		if (home)
			snprintf(file, sizeof file, "%s/.gitconfig", home);
		else {
			if (git_config_find_global(&found) < 0)
				fail(1, "error: there is no global settings file yet");
			snprintf(file, sizeof file, "%s", found.ptr);
		}
		check(git_config_open_ondisk(&config, file));
	} else if (repository) {
		check(git_repository_config(&config, repository));
		if (local || unset || arguments->count > 1) {
			git_config *all = config;
			check(git_config_open_level(&config, all, GIT_CONFIG_LEVEL_LOCAL));
		}
	} else {
		if (local || unset || arguments->count > 1)
			fail(128, "fatal: not in a git directory");
		check(git_config_open_default(&config));
	}
	if (pattern) {
		found_count = 0;
		check(git_config_foreach_match(config, pattern, print_found, end ? NULL : (void *)config));
		return !found_count;
	}
	if (list)
		return check(git_config_foreach(config, end ? print_setting : print_found, end ? NULL : (void *)config));
	if (unset && arguments->count == 1)
		return git_config_delete_entry(config, arguments->values[0]) < 0 ? 5 : 0;
	if (arguments->count == 2)
		return check(git_config_set_string(config, arguments->values[0], arguments->values[1]));
	if (arguments->count != 1)
		fail(129, "usage: git config [--global] <name> [<value>]");
	git_buf value = GIT_BUF_INIT;
	if (git_config_get_string_buf(&value, config, arguments->values[0]) < 0)
		return 1;
	say(out, "%s%c", value.ptr, end);
	return 0;
}

static int run_init(arguments_t *arguments)
{
	git_repository_init_options options = GIT_REPOSITORY_INIT_OPTIONS_INIT;
	options.flags = GIT_REPOSITORY_INIT_MKPATH;
	options.initial_head = take_value(arguments, "-b");
	if (!options.initial_head)
		options.initial_head = take_value(arguments, "--initial-branch");
	if (!options.initial_head)
		options.initial_head = "main";
	end_options(arguments);
	const char *path = to_full_path(arguments->count ? arguments->values[0] : ".");
	char inside[8300];
	snprintf(inside, sizeof inside, "%s/.git/HEAD", path);
	int is_there = exists(inside);
	check(git_repository_init_ext(&repository, path, &options));
	if (!is_quiet)
		say(out, "%s Git repository in %s\n", is_there ? "Reinitialized existing" : "Initialized empty", git_repository_path(repository));
	return 0;
}

static int run_version(arguments_t *arguments)
{
	say(out, "git version 2.0.0 (embedded-git, libgit2 " LIBGIT2_VERSION ")\n");
	return 0;
}

static int run_help(arguments_t *arguments);

static const struct {
	const char *name;
	int (*run)(arguments_t *);
	int needs_repository;
	const char *help;
} commands[] = {
	{ "clone", run_clone, 0, "copy a repository: git clone https://github.com/<owner>/<name>" },
	{ "status", run_status, 1, "what has changed" },
	{ "diff", run_diff, 1, "the changes as text; --staged, --stat" },
	{ "add", run_add, 1, "stage files for the next commit; -A for all" },
	{ "commit", run_commit, 1, "commit what is staged: -m \"message\"; -a, --amend" },
	{ "pull", run_pull, 1, "get the commits of the remote branch and merge them" },
	{ "push", run_push, 1, "send your commits; -u origin <branch> for a new branch" },
	{ "fetch", run_fetch, 1, "get the commits of the remote, and merge nothing" },
	{ "merge", run_merge, 1, "merge a branch into this one; --abort" },
	{ "branch", run_branch, 1, "list, create, rename (-m) and delete (-d) branches; -a, -v" },
	{ "switch", run_switch, 1, "go to another branch; -c <name> for a new one" },
	{ "checkout", run_checkout, 1, "go to a branch or commit, or take back files" },
	{ "restore", run_restore, 1, "take back changes of files; --staged" },
	{ "reset", run_reset, 1, "unstage, or go back to a commit; --soft, --hard" },
	{ "rm", run_rm, 1, "remove files; --cached keeps them on the disk" },
	{ "log", run_log, 1, "the commits; -n <number>, --oneline, --stat, a path" },
	{ "show", run_show, 1, "one commit, or <commit>:<file>" },
	{ "blame", run_blame, 1, "who wrote each line of a file" },
	{ "stash", run_stash, 1, "put changes aside: push, list, show, pop, apply, drop, clear" },
	{ "tag", run_tag, 1, "list, create and delete (-d) tags; -m \"message\"" },
	{ "clean", run_clean, 1, "delete files that git does not know: -f; -d for folders too" },
	{ "apply", run_apply, 1, "make the changes of a patch; --cached for the index only" },
	{ "remote", run_remote, 1, "the remotes; -v, add, remove, set-url" },
	{ "submodule", run_submodule, 1, "status, update" },
	{ "config", run_config, 0, "read and write settings; --global, --list" },
	{ "init", run_init, 0, "a new repository in a folder" },
	{ "ls-files", run_ls_files, 1, "the files of the index" },
	{ "ls-remote", run_ls_remote, 1, "the branches and tags of a remote; --tags, --heads" },
	{ "for-each-ref", run_for_each_ref, 1, "the branches and tags here; --format, --merged, --points-at" },
	{ "diff-tree", run_diff_tree, 1, "what differs between two commits; --raw, --numstat, -p" },
	{ "ls-tree", run_ls_tree, 1, "the files of a commit" },
	{ "cat-file", run_cat_file, 1, "an object" },
	{ "rev-parse", run_rev_parse, 1, "the id of a revision" },
	{ "help", run_help, 0, "this list" },
	{ "--help", run_help, 0, NULL },
	{ "version", run_version, 0, NULL },
	{ "--version", run_version, 0, NULL },
};

static int run_help(arguments_t *arguments)
{
	say(out, "A git that needs no installation:\n\n");
	for (size_t i = 0; i < sizeof commands / sizeof *commands; i++) {
		if (commands[i].help)
			say(out, "   %-10s %s\n", commands[i].name, commands[i].help);
	}
	say(out, "\nIt has no rebase, cherry-pick, revert, hooks, Git LFS and SSH.\n");
	return 0;
}

/** A page keeps no empty folders, and libgit2 takes a repository without these for none. */
static void mend_repository(void)
{
	char at[4096], path[4200];
	snprintf(at, sizeof at, "%s", folder);
	while (1) {
		snprintf(path, sizeof path, "%s/.git/HEAD", at);
		if (exists(path)) {
			static const char *names[] = { "objects", "refs", "refs/heads", "refs/tags" };
			for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
				snprintf(path, sizeof path, "%s/.git/%s", at, names[i]);
				make_folder(path);
			}
			return;
		}
		char *last = strrchr(at, '/');
		if (!last || last == at)
			return;
		*last = 0;
	}
}

/** Makes "-a -m text" of "-am text", as each command looks for its options one by one. */
static arguments_t split_options(int count, char **values)
{
	arguments_t arguments = { 0, NULL, -1 };
	size_t most = 1;
	for (int i = 0; i < count; i++)
		most += strlen(values[i]) + 1;
	arguments.values = calloc(most, sizeof(char *));
	for (int i = 0, is_value = 0; i < count; i++) {
		char *value = values[i];
		if (arguments.separator < 0 && !strcmp(value, "--"))
			arguments.separator = arguments.count;
		if (arguments.separator >= 0 || is_value || value[0] != '-' || !value[1] || value[1] == '-' || (value[1] >= '0' && value[1] <= '9') || !strncmp(value, "-u", 2) || !strncmp(value, "-U", 2)) {
			arguments.values[arguments.count++] = value;
			is_value = 0;
			continue;
		}
		for (char *letter = value + 1; *letter && !is_value; letter++) {
			asprintf(&arguments.values[arguments.count++], "-%c", *letter);
			is_value = strchr("mnbc", *letter) != NULL;
			if (is_value && letter[1]) {
				arguments.values[arguments.count++] = letter + 1;
				is_value = 0;
				break;
			}
		}
	}
	if (arguments.separator < 0)
		arguments.separator = arguments.count;
	return arguments;
}

static int run(int argc, char **argv)
{
	// Settings for one command. The IDE turns off with them what would start other programs, and nothing does here.
	is_literal = 0;
	while (argc > 0) {
		int count = 1;
		if (argc > 1 && !strcmp(argv[0], "-c"))
			count = 2;
		else if (argc > 1 && !strcmp(argv[0], "-C")) {
			folder = to_real_path(to_full_path(argv[1]));
			if (!exists(folder))
				fail(128, "fatal: cannot change to '%s': No such file or directory", argv[1]);
			count = 2;
		} else if (!strcmp(argv[0], "--literal-pathspecs"))
			is_literal = 1;
		else if (strcmp(argv[0], "--no-pager") && strcmp(argv[0], "--no-optional-locks"))
			break;
		argc -= count;
		argv += count;
	}
	if (argc == 0)
		return run_help(NULL);
	for (size_t i = 0; i < sizeof commands / sizeof *commands; i++) {
		if (strcmp(commands[i].name, argv[0]))
			continue;
		arguments_t arguments = split_options(argc - 1, argv + 1);
		mend_repository();
		if (git_repository_open_ext(&repository, folder, 0, NULL) < 0) {
			repository = NULL;
			if (commands[i].needs_repository)
				fail(128, "fatal: not a git repository (or any of the parent directories): .git");
		}
		is_quiet = take_flag(&arguments, "-q") | take_flag(&arguments, "--quiet");
		return commands[i].run(&arguments);
	}
	static const char *missing[] = { "rebase", "cherry-pick", "revert", "bisect", "worktree", "am" };
	for (size_t i = 0; i < sizeof missing / sizeof *missing; i++) {
		if (!strcmp(missing[i], argv[0]))
			fail(1, "error: the built-in git cannot do this: it has no %s.", argv[0]);
	}
	fail(1, "git: '%s' is not a command of this git. See 'git help'.", argv[0]);
}

double now(void)
{
	struct timespec time;
	clock_gettime(CLOCK_MONOTONIC, &time);
	return time.tv_sec * 1000.0 + time.tv_nsec / 1e6;
}

int run_command(const char *in, const char *home_folder, int has_colors, int count, char **arguments)
{
	run_number++;
	is_terminal = has_colors;
	home = home_folder;
	folder = "/";
	folder = to_full_path(in);
	int code = setjmp(end);
	if (!code) {
		check(use_command_memory());
		check(git_libgit2_init());
#if defined __EMSCRIPTEN__ || defined __ANDROID__ || TARGET_OS_IPHONE
		check(git_libgit2_opts(GIT_OPT_SET_OWNER_VALIDATION, 0)); // All files that the program can reach are its own.
#endif
		check(register_network());
		check(git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_GLOBAL, home));
		folder = to_real_path(folder);
		code = run(count, arguments);
	}
	flush(out);
	git_repository_free(repository);
	repository = NULL;
	unregister_network();
	close_packs();
	git_libgit2_shutdown();
	free_all();
	return code;
}
