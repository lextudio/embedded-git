// The commands that only read a repository.
#include "git.h"
#include <git2/sys/repository.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RED "\x1b[31m"
#define GREEN "\x1b[32m"
#define YELLOW "\x1b[33m"
#define CYAN "\x1b[36m"
#define BOLD "\x1b[1m"

static const char *color(const char *code) { return is_terminal ? code : ""; }
static const char *plain(void) { return is_terminal ? "\x1b[0m" : ""; }

// ---- status

static int is_intent(git_index *index, const char *path)
{
	const git_index_entry *entry = git_index_get_bypath(index, path, 0);
	return entry && entry->flags_extended & GIT_INDEX_ENTRY_INTENT_TO_ADD;
}

typedef struct { char index, files; const char *path, *before; } change_t;

static change_t to_change(git_index *index, const git_status_entry *entry)
{
	unsigned status = entry->status;
	const git_diff_delta *staged = entry->head_to_index, *unstaged = entry->index_to_workdir;
	change_t change = { ' ', ' ', unstaged ? unstaged->new_file.path : staged->new_file.path, NULL };
	if (status & GIT_STATUS_CONFLICTED) {
		const git_index_entry *base, *ours, *theirs;
		change.index = change.files = 'U';
		if (!git_index_conflict_get(&base, &ours, &theirs, index, change.path)) {
			if (!base && ours && theirs)
				change.index = change.files = 'A';
			else if (base && !ours)
				change.index = 'D';
			else if (base && !theirs)
				change.files = 'D';
		}
		return change;
	}
	if (status & GIT_STATUS_WT_NEW)
		return (change_t){ '?', '?', change.path, NULL };
	if (status & GIT_STATUS_IGNORED)
		return (change_t){ '!', '!', change.path, NULL };
	if (status & GIT_STATUS_INDEX_NEW && is_intent(index, change.path))
		return (change_t){ ' ', status & GIT_STATUS_WT_DELETED ? 'D' : 'A', change.path, NULL };
	change.index = status & GIT_STATUS_INDEX_NEW ? 'A' : status & GIT_STATUS_INDEX_DELETED ? 'D' : status & GIT_STATUS_INDEX_RENAMED ? 'R'
		: status & GIT_STATUS_INDEX_TYPECHANGE ? 'T' : status & GIT_STATUS_INDEX_MODIFIED ? 'M' : ' ';
	change.files = status & GIT_STATUS_WT_DELETED ? 'D' : status & GIT_STATUS_WT_TYPECHANGE ? 'T' : status & GIT_STATUS_WT_MODIFIED ? 'M' : ' ';
	if (change.index == 'R')
		change.before = staged->old_file.path;
	return change;
}

/** A path from the working tree's root, as seen from the current folder. */
static const char *to_relative(const char *path)
{
	static char texts[2][8300];
	static int next;
	char *text = texts[next++ % 2], *at = text;
	const char *folder = to_repository_path(".");
	size_t same = 0, length = strlen(folder);
	if (!length)
		return path;
	for (size_t i = 0; i <= length; i++) {
		char c = i == length ? '/' : folder[i];
		if (path[i] != c)
			break;
		if (c == '/')
			same = i + 1;
	}
	if (same <= length) {
		at += sprintf(at, "../");
		for (const char *c = folder + same; *c; c++) {
			if (*c == '/')
				at += sprintf(at, "../");
		}
	}
	snprintf(at, 4200, "%s", path + same);
	return *text ? text : "./";
}

static void print_path(const char *path)
{
	const char *quote = strpbrk(path, " \"") ? "\"" : "";
	say(out, "%s%s%s", quote, path, quote);
}

/** One part of the long form; `side` is 0 for the index and 1 for the files. */
static void print_part(const change_t *changes, size_t count, int side, const char *title, const char *hint, const char *paint)
{
	int is_empty = 1;
	for (size_t i = 0; i < count; i++) {
		char kind = side ? changes[i].files : changes[i].index;
		if (kind == ' ' || kind == '?' || kind == '!' || kind == 'U')
			continue;
		if (is_empty)
			say(out, "%s\n%s", title, hint);
		is_empty = 0;
		const char *name = kind == 'A' ? "new file:   " : kind == 'D' ? "deleted:    " : kind == 'R' ? "renamed:    " : kind == 'T' ? "typechange: " : "modified:   ";
		say(out, "\t%s%s%s%s%s%s\n", color(paint), name, kind == 'R' ? changes[i].before : "", kind == 'R' ? " -> " : "", changes[i].path, plain());
	}
	if (!is_empty)
		put_char(out, '\n');
}

static void print_branch_state(void)
{
	git_reference *head, *upstream;
	if (git_repository_head_detached(repository) == 1) {
		git_commit *commit = find_head();
		say(out, "HEAD detached at %s\n", short_id(git_commit_id(commit)));
		return;
	}
	check(git_reference_lookup(&head, repository, "HEAD"));
	say(out, "On branch %s\n", git_reference_symbolic_target(head) + strlen("refs/heads/"));
	if (git_repository_head(&head, repository) < 0) {
		say(out, "\nNo commits yet\n\n");
		return;
	}
	size_t ahead, behind;
	if (git_branch_upstream(&upstream, head) < 0 || git_graph_ahead_behind(&ahead, &behind, repository, git_reference_target(head), git_reference_target(upstream)) < 0)
		return;
	const char *name = git_reference_shorthand(upstream);
	if (ahead && behind)
		say(out, "Your branch and '%s' have diverged,\nand have %zu and %zu different commits each, respectively.\n  (use \"git pull\" if you want to integrate the remote branch with yours)\n\n", name, ahead, behind);
	else if (ahead)
		say(out, "Your branch is ahead of '%s' by %zu commit%s.\n  (use \"git push\" to publish your local commits)\n\n", name, ahead, ahead > 1 ? "s" : "");
	else if (behind)
		say(out, "Your branch is behind '%s' by %zu commit%s, and can be fast-forwarded.\n  (use \"git pull\" to update your local branch)\n\n", name, behind, behind > 1 ? "s" : "");
	else
		say(out, "Your branch is up to date with '%s'.\n\n", name);
}

int run_status(arguments_t *arguments)
{
	int is_porcelain = take_flag(arguments, "--porcelain=v1") | take_flag(arguments, "--porcelain"), is_short = is_porcelain | take_flag(arguments, "-s") | take_flag(arguments, "--short");
	char *untracked = take_value(arguments, "--untracked-files"), *ignored = take_value(arguments, "--ignored");
	int all = take_flag(arguments, "-uall") || (untracked && !strcmp(untracked, "all")), none = take_flag(arguments, "-uno") || (untracked && !strcmp(untracked, "no"));
	int has_ignored = take_flag(arguments, "--ignored") || (ignored && strcmp(ignored, "no"));
	end_options(arguments);
	git_status_options options = GIT_STATUS_OPTIONS_INIT;
	// What the look has found out about unchanged files is kept in the index, which makes the next one fast.
	options.flags = GIT_STATUS_OPT_UPDATE_INDEX | GIT_STATUS_OPT_RENAMES_HEAD_TO_INDEX | (none ? 0 : GIT_STATUS_OPT_INCLUDE_UNTRACKED)
		| (all ? GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS : 0) | (has_ignored ? GIT_STATUS_OPT_INCLUDE_IGNORED : 0);
	if (arguments->count) {
		options.pathspec = to_paths(arguments, 0);
		options.flags |= GIT_STATUS_OPT_DISABLE_PATHSPEC_MATCH;
	}
	git_status_list *list;
	git_index *index;
	check(git_status_list_new(&list, repository, &options));
	check(git_repository_index(&index, repository));
	size_t count = git_status_list_entrycount(list);
	change_t *changes = calloc(count + 1, sizeof *changes);
	int staged = 0, unstaged = 0, unknown = 0, conflicts = 0;
	for (size_t i = 0; i < count; i++) {
		change_t change = changes[i] = to_change(index, git_status_byindex(list, i));
		if (git_status_byindex(list, i)->status & GIT_STATUS_CONFLICTED)
			conflicts++;
		else if (change.index == '?')
			unknown++;
		else if (change.index != '!') {
			staged += change.index != ' ';
			unstaged += change.files != ' ';
		}
	}
	if (!is_porcelain) {
		for (size_t i = 0; i < count; i++) {
			changes[i].path = strdup(to_relative(changes[i].path));
			if (changes[i].before)
				changes[i].before = strdup(to_relative(changes[i].before));
		}
	}
	if (is_short) {
		for (int part = 0; part < 2; part++) { // Files that Git does not know come last.
			for (size_t i = 0; i < count; i++) {
				change_t change = changes[i];
				if ((change.index == '?' || change.index == '!') != part)
					continue;
				say(out, "%s%c%s%s%c%s ", color(part ? RED : GREEN), change.index, plain(), color(RED), change.files, plain());
				if (change.before) {
					print_path(change.before);
					say(out, " -> ");
				}
				print_path(change.path);
				put_char(out, '\n');
			}
		}
		return 0;
	}
	int is_unborn = !find_head();
	print_branch_state();
	if (git_repository_state(repository) == GIT_REPOSITORY_STATE_MERGE)
		say(out, "%s\n\n", conflicts ? "You have unmerged paths.\n  (fix conflicts, use \"git add <file>\" and run \"git commit\")\n  (use \"git merge --abort\" to abort the merge)"
			: "All conflicts fixed but you are still merging.\n  (use \"git commit\" to conclude merge)");
	for (size_t i = 0, is_first = 1; conflicts && i < count; i++) {
		if (!(git_status_byindex(list, i)->status & GIT_STATUS_CONFLICTED))
			continue;
		if (is_first)
			say(out, "Unmerged paths:\n%s  (use \"git add <file>...\" to mark resolution)\n",
				git_repository_state(repository) == GIT_REPOSITORY_STATE_MERGE ? "" : "  (use \"git restore --staged <file>...\" to unstage)\n");
		is_first = 0;
		const char *kind = changes[i].index == 'A' ? "both added:      " : changes[i].index == 'D' ? "deleted by us:   " : changes[i].files == 'D' ? "deleted by them: " : "both modified:   ";
		say(out, "\t%s%s%s%s\n", color(RED), kind, changes[i].path, plain());
		changes[i].index = changes[i].files = ' ';
	}
	if (conflicts)
		put_char(out, '\n');
	print_part(changes, count, 0, "Changes to be committed:", is_unborn ? "  (use \"git rm --cached <file>...\" to unstage)\n" : "  (use \"git restore --staged <file>...\" to unstage)\n", GREEN);
	int is_gone = 0;
	for (size_t i = 0; i < count; i++)
		is_gone |= changes[i].files == 'D';
	print_part(changes, count, 1, "Changes not staged for commit:", is_gone ? "  (use \"git add/rm <file>...\" to update what will be committed)\n  (use \"git restore <file>...\" to discard changes in working directory)\n"
		: "  (use \"git add <file>...\" to update what will be committed)\n  (use \"git restore <file>...\" to discard changes in working directory)\n", RED);
	if (unknown) {
		say(out, "Untracked files:\n  (use \"git add <file>...\" to include in what will be committed)\n");
		for (size_t i = 0; i < count; i++) {
			if (changes[i].index == '?')
				say(out, "\t%s%s%s\n", color(RED), changes[i].path, plain());
		}
		put_char(out, '\n');
	}
	if (!staged)
		say(out, "%s\n", unstaged || conflicts ? "no changes added to commit (use \"git add\" and/or \"git commit -a\")"
			: unknown ? "nothing added to commit but untracked files present (use \"git add\" to track)" : is_unborn ? "nothing to commit (create/copy files and use \"git add\" to track)" : "nothing to commit, working tree clean");
	return 0;
}

// ---- diff

static int print_line(const git_diff_delta *delta, const git_diff_hunk *hunk, const git_diff_line *line, void *_)
{
	char origin = line->origin;
	const char *paint = origin == '+' ? GREEN : origin == '-' ? RED : origin == GIT_DIFF_LINE_FILE_HDR ? BOLD : origin == GIT_DIFF_LINE_HUNK_HDR ? CYAN : "";
	size_t length = line->content_len;
	int ends = length && line->content[length - 1] == '\n';
	put_text(out, color(paint));
	if (origin == '+' || origin == '-' || origin == ' ')
		put_char(out, origin);
	put(out, line->content, length - ends);
	put_text(out, *paint ? plain() : "");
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

void print_diff(git_diff *diff, int has_stat, int has_names)
{
	find_renames(diff);
	if (has_names) {
		for (size_t i = 0; i < git_diff_num_deltas(diff); i++) {
			const git_diff_delta *delta = git_diff_get_delta(diff, i);
			if (has_names > 1)
				say(out, "%c\t", git_diff_status_char(delta->status));
			say(out, "%s\n", delta->new_file.path);
		}
	} else if (has_stat) {
		git_diff_stats *stats;
		git_buf text = GIT_BUF_INIT;
		check(git_diff_get_stats(&stats, diff));
		check(git_diff_stats_to_buf(&text, stats, GIT_DIFF_STATS_FULL, 80));
		put_text(out, text.ptr);
		git_buf_dispose(&text);
		git_diff_stats_free(stats);
	} else
		check(git_diff_print(diff, GIT_DIFF_FORMAT_PATCH, print_line, NULL));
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

int run_diff(arguments_t *arguments)
{
	int staged = take_flag(arguments, "--staged") | take_flag(arguments, "--cached"), has_stat = take_flag(arguments, "--stat");
	int has_names = take_flag(arguments, "--name-only") ? 1 : take_flag(arguments, "--name-status") ? 2 : 0;
	int separator = end_options(arguments), first = 0;
	git_tree *trees[2] = { 0 };
	git_object *object;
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
		check(git_object_peel((git_object **)&trees[first++], object, GIT_OBJECT_TREE));
	}
	git_diff_options options = GIT_DIFF_OPTIONS_INIT;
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
	print_diff(diff, has_stat, has_names);
	return 0;
}

// ---- log and show

static void print_date(git_time when)
{
	time_t local = when.time + when.offset * 60;
	struct tm parts;
	char text[64];
	gmtime_r(&local, &parts);
	strftime(text, sizeof text, "%a %b %e %H:%M:%S %Y", &parts);
	int offset = abs(when.offset);
	say(out, "%s %c%02d%02d", text, when.offset < 0 ? '-' : '+', offset / 60, offset % 60);
}

/** The names that point to a commit, as "(HEAD -> main, origin/main)". */
static void print_names(const git_oid *id)
{
	static int known;
	static struct { git_oid id; char *name; } *names;
	static size_t count;
	if (known != run_number) {
		known = run_number;
		count = 0;
		names = malloc(1000 * sizeof *names);
		git_reference_iterator *references;
		git_reference *reference;
		check(git_reference_iterator_new(&references, repository));
		while (count < 1000 && !git_reference_next(&reference, references)) {
			git_object *commit;
			if (git_reference_type(reference) == GIT_REFERENCE_SYMBOLIC || git_reference_peel(&commit, reference, GIT_OBJECT_COMMIT) < 0)
				continue;
			names[count].id = *git_object_id(commit);
			asprintf(&names[count++].name, "%s%s%s", git_reference_is_branch(reference) && git_branch_is_head(reference) == 1 ? "HEAD -> " : "",
				git_reference_is_tag(reference) ? "tag: " : "", git_reference_shorthand(reference));
		}
	}
	int is_first = 1;
	for (int part = 0; part < 2; part++) {
		for (size_t i = 0; i < count; i++) {
			if (!git_oid_equal(&names[i].id, id) || !!strncmp(names[i].name, "HEAD", 4) != part)
				continue;
			say(out, "%s%s%s", color(YELLOW), is_first ? " (" : ", ", names[i].name);
			is_first = 0;
		}
	}
	put_text(out, is_first ? "" : ")");
}

static void print_commit(git_commit *commit, int is_short)
{
	const git_oid *id = git_commit_id(commit);
	if (is_short) {
		say(out, "%s%s", color(YELLOW), short_id(id));
		if (is_terminal)
			print_names(id);
		say(out, "%s %s\n", plain(), git_commit_summary(commit));
		return;
	}
	const git_signature *author = git_commit_author(commit);
	say(out, "%scommit %s", color(YELLOW), git_oid_tostr_s(id));
	if (is_terminal)
		print_names(id);
	say(out, "%s\n", plain());
	if (git_commit_parentcount(commit) > 1) {
		say(out, "Merge:");
		for (unsigned i = 0; i < git_commit_parentcount(commit); i++)
			say(out, " %s", short_id(git_commit_parent_id(commit, i)));
		put_char(out, '\n');
	}
	say(out, "Author: %s <%s>\nDate:   ", author->name, author->email);
	print_date(author->when);
	say(out, "\n\n");
	for (const char *line = git_commit_message(commit); *line;) {
		size_t length = strcspn(line, "\n");
		say(out, length ? "    %.*s\n" : "\n", (int)length, line);
		line += length + (line[length] == '\n');
	}
}

/** What a commit changed against one of its parents, or against nothing. */
static git_diff *diff_to_parent(git_commit *commit, unsigned number, git_strarray paths)
{
	git_tree *tree, *before = NULL;
	git_commit *parent;
	git_diff *diff;
	git_diff_options options = GIT_DIFF_OPTIONS_INIT;
	options.pathspec = paths;
	options.flags |= GIT_DIFF_DISABLE_PATHSPEC_MATCH;
	check(git_commit_tree(&tree, commit));
	if (git_commit_parentcount(commit) > number && !git_commit_parent(&parent, commit, number)) { // A shallow clone does not have it.
		check(git_commit_tree(&before, parent));
		git_commit_free(parent);
	}
	check(git_diff_tree_to_tree(&diff, repository, before, tree, &options));
	git_tree_free(before);
	git_tree_free(tree);
	return diff;
}

/** A merge has changed the paths only if it differs from each parent. */
static int has_changed(git_commit *commit, git_strarray paths)
{
	unsigned parents = git_commit_parentcount(commit);
	for (unsigned i = 0; i < (parents ? parents : 1); i++) {
		git_diff *diff = diff_to_parent(commit, i, paths);
		size_t count = git_diff_num_deltas(diff);
		git_diff_free(diff);
		if (!count)
			return 0;
	}
	return 1;
}

enum { MOST_IN_TERMINAL = 100 };

int run_log(arguments_t *arguments)
{
	int is_short = take_flag(arguments, "--oneline"), has_stat = take_flag(arguments, "--stat"), has_patch = take_flag(arguments, "-p") | take_flag(arguments, "--patch");
	int all = take_flag(arguments, "--all");
	char *number = take_value(arguments, "-n");
	if (!number)
		number = take_value(arguments, "--max-count");
	long limit = number ? atol(number) : -1;
	for (int i = 0; i < arguments->separator; i++) {
		char *rest, *argument = arguments->values[i];
		if (argument[0] != '-' || argument[1] < '0' || argument[1] > '9')
			continue;
		limit = strtol(argument + 1, &rest, 10);
		if (!*rest)
			take_flag(arguments, argument);
	}
	int separator = end_options(arguments), first = 0;
	git_revwalk *walk;
	check(git_revwalk_new(&walk, repository));
	check(git_revwalk_sorting(walk, GIT_SORT_TIME));
	while (first < arguments->count && (separator < 0 || first < separator)) {
		char *revision = arguments->values[first];
		git_object *object;
		if (strstr(revision, ".."))
			check(git_revwalk_push_range(walk, revision));
		else if (!git_revparse_single(&object, repository, *revision == '^' ? revision + 1 : revision)) {
			check(git_object_peel(&object, object, GIT_OBJECT_COMMIT));
			check(*revision == '^' ? git_revwalk_hide(walk, git_object_id(object)) : git_revwalk_push(walk, git_object_id(object)));
		} else {
			if (separator >= 0 || !exists(to_full_path(revision)))
				fail(128, "fatal: ambiguous argument '%s': unknown revision or path not in the working tree.", revision);
			break;
		}
		first++;
	}
	if (all)
		check(git_revwalk_push_glob(walk, "*"));
	if (!first) {
		if (!find_head())
			fail(128, "fatal: your current branch does not have any commits yet");
		check(git_revwalk_push_head(walk));
	}
	git_strarray paths = to_paths(arguments, first);
	int is_limited = limit < 0 && is_terminal;
	if (is_limited)
		limit = MOST_IN_TERMINAL; // There is no pager.
	git_oid id;
	for (long shown = 0; !git_revwalk_next(&id, walk);) {
		git_commit *commit;
		check(git_commit_lookup(&commit, repository, &id));
		if (!paths.count || has_changed(commit, paths)) {
			if (shown++ == limit) {
				if (is_limited)
					say(err, "(The latest %d commits. git log -n <number> shows more.)\n", MOST_IN_TERMINAL);
				break;
			}
			if (shown > 1 && !is_short)
				put_char(out, '\n');
			print_commit(commit, is_short);
			if ((has_stat || has_patch) && git_commit_parentcount(commit) < 2) {
				git_diff *diff = diff_to_parent(commit, 0, paths);
				put_text(out, is_short ? "" : "\n");
				print_diff(diff, has_stat, 0);
				git_diff_free(diff);
			}
		}
		git_commit_free(commit);
	}
	return 0;
}

static void print_blob(git_blob *blob)
{
	put(out, git_blob_rawcontent(blob), git_blob_rawsize(blob));
}

static void print_tree(git_tree *tree, const char *folder, int is_recursive)
{
	for (size_t i = 0; i < git_tree_entrycount(tree); i++) {
		const git_tree_entry *entry = git_tree_entry_byindex(tree, i);
		const char *name = git_tree_entry_name(entry);
		if (is_recursive && git_tree_entry_type(entry) == GIT_OBJECT_TREE) {
			char path[4200];
			git_tree *below;
			snprintf(path, sizeof path, "%s%s/", folder, name);
			check(git_tree_lookup(&below, repository, git_tree_entry_id(entry)));
			print_tree(below, path, 1);
			git_tree_free(below);
			continue;
		}
		say(out, "%06o %s %s\t%s%s\n", git_tree_entry_filemode(entry), git_object_type2string(git_tree_entry_type(entry)), git_oid_tostr_s(git_tree_entry_id(entry)), folder, name);
	}
}

static void print_tag(git_tag *tag)
{
	const git_signature *tagger = git_tag_tagger(tag);
	const char *message = git_tag_message(tag);
	say(out, "%stag %s%s\n", color(YELLOW), git_tag_name(tag), plain());
	if (tagger) {
		say(out, "Tagger: %s <%s>\nDate:   ", tagger->name, tagger->email);
		print_date(tagger->when);
		put_char(out, '\n');
	}
	say(out, "\n%s\n", message ? message : "");
}

int run_show(arguments_t *arguments)
{
	int has_stat = take_flag(arguments, "--stat"), is_short = take_flag(arguments, "--oneline");
	int has_names = take_flag(arguments, "--name-only") ? 1 : take_flag(arguments, "--name-status") ? 2 : 0;
	end_options(arguments);
	git_object *object = find_object(arguments->count ? arguments->values[0] : "HEAD", GIT_OBJECT_ANY);
	while (git_object_type(object) == GIT_OBJECT_TAG) {
		if (!is_short)
			print_tag((git_tag *)object);
		check(git_tag_target(&object, (git_tag *)object));
	}
	if (git_object_type(object) == GIT_OBJECT_BLOB)
		print_blob((git_blob *)object);
	else if (git_object_type(object) == GIT_OBJECT_TREE)
		print_tree((git_tree *)object, "", 0);
	else {
		git_commit *commit = (git_commit *)object;
		print_commit(commit, is_short);
		if (git_commit_parentcount(commit) < 2) {
			put_text(out, is_short ? "" : "\n");
			print_diff(diff_to_parent(commit, 0, to_paths(arguments, 1)), has_stat, has_names);
		}
	}
	return 0;
}

// ---- blame

static void print_blame_header(const git_blame_hunk *hunk, const char *path)
{
	if (git_oid_is_zero(&hunk->final_commit_id)) {
		say(out, "author Not Committed Yet\nauthor-mail <not.committed.yet>\nauthor-time %lld\nauthor-tz +0000\nsummary Version of %s from %s\nfilename %s\n", (long long)time(NULL), path, path, path);
		return;
	}
	const git_signature *author = hunk->final_signature;
	int offset = abs(author->when.offset);
	say(out, "author %s\nauthor-mail <%s>\nauthor-time %lld\nauthor-tz %c%02d%02d\nsummary %s\nfilename %s\n", author->name, author->email, (long long)author->when.time,
		author->when.offset < 0 ? '-' : '+', offset / 60, offset % 60, hunk->summary ? hunk->summary : "", hunk->orig_path ? hunk->orig_path : path);
}

int run_blame(arguments_t *arguments)
{
	int is_porcelain = take_flag(arguments, "--porcelain") | take_flag(arguments, "-p");
	end_options(arguments);
	if (arguments->count != 1)
		fail(129, "usage: git blame [--porcelain] <file>");
	char *path = to_repository_path(arguments->values[0]);
	git_oid id;
	git_blob *blob; // With the line ends that the repository has.
	check(git_blob_create_from_workdir(&id, repository, path));
	check(git_blob_lookup(&blob, repository, &id));
	const char *text = git_blob_rawcontent(blob), *text_end = text + git_blob_rawsize(blob);
	git_blame *committed, *blame;
	if (git_blame_file(&committed, repository, path, NULL) < 0)
		fail(128, "fatal: no such path '%s' in HEAD", path);
	check(git_blame_buffer(&blame, committed, text, git_blob_rawsize(blob)));
	git_oid *shown = calloc(git_blame_hunkcount(blame) + 1, sizeof *shown);
	size_t shown_count = 0, line = 1;
	for (size_t i = 0; i < git_blame_hunkcount(blame); i++) {
		const git_blame_hunk *hunk = git_blame_hunk_byindex(blame, i);
		int is_open = git_oid_is_zero(&hunk->final_commit_id);
		for (size_t n = 0; n < hunk->lines_in_hunk && text < text_end; n++, line++) {
			const char *line_end = memchr(text, '\n', text_end - text);
			int length = (line_end ? line_end : text_end) - text;
			if (is_porcelain) {
				say(out, "%s %zu %zu", git_oid_tostr_s(&hunk->final_commit_id), hunk->orig_start_line_number + n, line);
				if (n)
					put_char(out, '\n');
				else {
					say(out, " %zu\n", hunk->lines_in_hunk);
					int is_known = 0;
					for (size_t k = 0; k < shown_count && !is_known; k++)
						is_known = git_oid_equal(&shown[k], &hunk->final_commit_id);
					if (!is_known) {
						shown[shown_count++] = hunk->final_commit_id;
						print_blame_header(hunk, path);
					}
				}
				say(out, "\t%.*s\n", length, text);
			} else {
				char date[32] = "";
				time_t when = is_open ? time(NULL) : hunk->final_signature->when.time;
				struct tm parts;
				strftime(date, sizeof date, "%Y-%m-%d", gmtime_r(&when, &parts));
				say(out, "%.8s (%-20.20s %s %4zu) %.*s\n", git_oid_tostr_s(&hunk->final_commit_id), is_open ? "Not Committed Yet" : hunk->final_signature->name, date, line, length, text);
			}
			text += length + !!line_end;
		}
	}
	return 0;
}

// ---- Objects

int run_ls_tree(arguments_t *arguments)
{
	int is_recursive = take_flag(arguments, "-r");
	end_options(arguments);
	if (!arguments->count)
		fail(129, "usage: git ls-tree [-r] <revision> [<path>...]");
	git_tree *tree = (git_tree *)find_object(arguments->values[0], GIT_OBJECT_TREE), *below;
	if (arguments->count == 1) {
		const char *folder = to_repository_path(".");
		git_tree_entry *entry;
		if (*folder && !git_tree_entry_bypath(&entry, tree, folder))
			check(git_tree_lookup(&tree, repository, git_tree_entry_id(entry)));
		print_tree(tree, "", is_recursive);
	}
	for (int i = 1; i < arguments->count; i++) {
		git_tree_entry *entry;
		if (git_tree_entry_bypath(&entry, tree, to_repository_path(arguments->values[i])) < 0)
			continue;
		if (is_recursive && git_tree_entry_type(entry) == GIT_OBJECT_TREE) {
			char folder[4200];
			snprintf(folder, sizeof folder, "%s/", arguments->values[i]);
			check(git_tree_lookup(&below, repository, git_tree_entry_id(entry)));
			print_tree(below, folder, 1);
		} else // The path as it was given, from the current folder.
			say(out, "%06o %s %s\t%s\n", git_tree_entry_filemode(entry), git_object_type2string(git_tree_entry_type(entry)), git_oid_tostr_s(git_tree_entry_id(entry)), arguments->values[i]);
	}
	return 0;
}

int run_cat_file(arguments_t *arguments)
{
	int has_type = take_flag(arguments, "-t"), has_size = take_flag(arguments, "-s"), is_pretty = take_flag(arguments, "-p"), is_question = take_flag(arguments, "-e");
	end_options(arguments);
	if (arguments->count != (has_type || has_size || is_pretty || is_question ? 1 : 2))
		fail(129, "usage: git cat-file (-t | -s | -p | -e | <type>) <object>");
	git_object *object;
	if (is_question)
		return git_revparse_single(&object, repository, arguments->values[0]) < 0;
	object = find_object(arguments->values[arguments->count - 1], arguments->count == 2 ? git_object_string2type(arguments->values[0]) : GIT_OBJECT_ANY);
	git_odb *database;
	git_odb_object *raw;
	check(git_repository_odb(&database, repository));
	int result = git_odb_read(&raw, database, git_object_id(object));
	git_odb_free(database);
	check(result);
	if (has_type)
		say(out, "%s\n", git_object_type2string(git_object_type(object)));
	else if (has_size)
		say(out, "%zu\n", git_odb_object_size(raw));
	else if (is_pretty && git_object_type(object) == GIT_OBJECT_TREE)
		print_tree((git_tree *)object, "", 0);
	else
		put(out, git_odb_object_data(raw), git_odb_object_size(raw));
	return 0;
}

int run_ls_files(arguments_t *arguments)
{
	int has_ids = take_flag(arguments, "-s") | take_flag(arguments, "--stage");
	end_options(arguments);
	git_strarray paths = to_paths(arguments, 0);
	git_index *index;
	check(git_repository_index(&index, repository));
	for (size_t i = 0; i < git_index_entrycount(index); i++) {
		const git_index_entry *entry = git_index_get_byindex(index, i);
		int is_wanted = !paths.count;
		for (size_t n = 0; n < paths.count && !is_wanted; n++) {
			size_t length = strlen(paths.strings[n]);
			is_wanted = !strncmp(entry->path, paths.strings[n], length) && (!entry->path[length] || entry->path[length] == '/');
		}
		if (!is_wanted)
			continue;
		if (has_ids)
			say(out, "%06o %s %d\t", entry->mode, git_oid_tostr_s(&entry->id), git_index_entry_stage(entry));
		say(out, "%s\n", entry->path);
	}
	return 0;
}

int run_rev_parse(arguments_t *arguments)
{
	if (take_flag(arguments, "--show-toplevel")) {
		const char *root = git_repository_workdir(repository);
		say(out, "%.*s\n", root ? (int)strlen(root) - 1 : 0, root);
	}
	if (take_flag(arguments, "--git-dir"))
		say(out, "%.*s\n", (int)strlen(git_repository_path(repository)) - 1, git_repository_path(repository));
	if (take_flag(arguments, "--is-inside-work-tree"))
		say(out, "%s\n", git_repository_workdir(repository) ? "true" : "false");
	int has_name = take_flag(arguments, "--abbrev-ref"), is_short = take_flag(arguments, "--short");
	take_flag(arguments, "--verify");
	end_options(arguments);
	for (int i = 0; i < arguments->count; i++) {
		git_reference *reference;
		git_object *object;
		if (has_name && !git_reference_dwim(&reference, repository, arguments->values[i]) && !git_reference_resolve(&reference, reference))
			say(out, "%s\n", git_repository_head_detached(repository) == 1 && !strcmp(arguments->values[i], "HEAD") ? "HEAD" : git_reference_shorthand(reference));
		else {
			object = find_object(arguments->values[i], GIT_OBJECT_ANY);
			say(out, "%s\n", is_short ? short_id(git_object_id(object)) : git_oid_tostr_s(git_object_id(object)));
		}
	}
	return 0;
}
