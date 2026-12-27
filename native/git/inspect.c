// The commands that only read a repository.
#include "git.h"
#include <git2/sys/repository.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RED "\x1b[31m"
#define GREEN "\x1b[32m"
#define YELLOW "\x1b[33m"

static const char *color(const char *code) { return is_terminal ? code : ""; }
static const char *plain(void) { return is_terminal ? "\x1b[0m" : ""; }

// ---- status

static int is_intent(git_index *index, const char *path)
{
	const git_index_entry *entry = git_index_get_bypath(index, path, 0);
	return entry && entry->flags_extended & GIT_INDEX_ENTRY_INTENT_TO_ADD;
}

typedef struct { char index, files; const char *path, *before; const git_status_entry *entry; } change_t;

static change_t to_change(git_index *index, const git_status_entry *entry)
{
	unsigned status = entry->status;
	const git_diff_delta *staged = entry->head_to_index, *unstaged = entry->index_to_workdir;
	change_t change = { ' ', ' ', unstaged ? unstaged->new_file.path : staged->new_file.path, NULL, entry };
	if (status & GIT_STATUS_CONFLICTED) {
		const git_index_entry *base, *ours, *theirs;
		change.index = change.files = 'U';
		if (!git_index_conflict_get(&base, &ours, &theirs, index, change.path)) {
			if (!base && ours && theirs)
				change.index = change.files = 'A';
			else if (!base && ours)
				change.index = 'A';
			else if (!base)
				change.files = 'A';
			else {
				change.index = ours ? 'U' : 'D';
				change.files = theirs ? 'U' : 'D';
			}
		}
		return change;
	}
	if (status & GIT_STATUS_WT_NEW && !(status & GIT_STATUS_INDEX_DELETED))
		return (change_t){ '?', '?', change.path, NULL, entry };
	if (status & GIT_STATUS_IGNORED)
		return (change_t){ '!', '!', change.path, NULL, entry };
	if (status & GIT_STATUS_INDEX_NEW && is_intent(index, change.path))
		return (change_t){ ' ', status & GIT_STATUS_WT_DELETED ? 'D' : 'A', change.path, NULL, entry };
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

static void print_id_of(const git_oid *id) { say(out, " %s", git_oid_tostr_s(id)); }

/** What changed in a submodule: another commit, files, and files that it does not know. */
static void print_submodule_state(const char *path)
{
	unsigned status = 0;
	git_submodule_status(&status, repository, path, GIT_SUBMODULE_IGNORE_NONE);
	say(out, " S%c%c%c", status & GIT_SUBMODULE_STATUS_WD_MODIFIED ? 'C' : '.',
		status & (GIT_SUBMODULE_STATUS_WD_INDEX_MODIFIED | GIT_SUBMODULE_STATUS_WD_WD_MODIFIED) ? 'M' : '.', status & GIT_SUBMODULE_STATUS_WD_UNTRACKED ? 'U' : '.');
}

/** The form for programs that has everything. */
static void print_porcelain(git_index *index, const change_t *changes, size_t count, int is_z)
{
	char end = is_z ? 0 : '\n';
	for (int part = 0; part < 4; part++) {
		for (size_t i = 0; i < count; i++) {
			const change_t *change = &changes[i];
			int is_conflict = !!(change->entry->status & GIT_STATUS_CONFLICTED);
			if ((change->index == '?' ? 2 : change->index == '!' ? 3 : is_conflict) != part)
				continue;
			if (part > 1)
				say(out, "%c ", change->index);
			else if (is_conflict) {
				const git_index_entry *sides[3] = { 0 }, *known;
				static const git_oid none;
				check(git_index_conflict_get(&sides[0], &sides[1], &sides[2], index, change->path));
				known = sides[1] ? sides[1] : sides[2] ? sides[2] : sides[0];
				say(out, "u %c%c", change->index, change->files);
				if (known->mode == GIT_FILEMODE_COMMIT)
					print_submodule_state(change->path);
				else
					put_text(out, " N...");
				for (int side = 0; side < 3; side++)
					say(out, " %06o", sides[side] ? sides[side]->mode : 0);
				char *file;
				asprintf(&file, "%s%s", git_repository_workdir(repository), change->path);
				say(out, " %06o", file_mode(file));
				for (int side = 0; side < 3; side++)
					print_id_of(sides[side] ? &sides[side]->id : &none);
				put_char(out, ' ');
			} else {
				const git_diff_delta *staged = change->entry->head_to_index, *unstaged = change->entry->index_to_workdir;
				git_diff_file head = staged ? staged->old_file : unstaged->old_file, wanted = staged ? staged->new_file : unstaged->old_file;
				if (change->index == ' ' && change->files == 'A') // Only the wish to add it.
					head = wanted = (git_diff_file){ 0 };
				unsigned mode = change->index == 'D' ? 0 : unstaged ? unstaged->new_file.mode : wanted.mode;
				say(out, "%c %c%c", change->before ? '2' : '1', change->index == ' ' ? '.' : change->index, change->files == ' ' ? '.' : change->files);
				if (head.mode == GIT_FILEMODE_COMMIT || wanted.mode == GIT_FILEMODE_COMMIT)
					print_submodule_state(change->path);
				else
					put_text(out, " N...");
				say(out, " %06o %06o %06o", head.mode, wanted.mode, mode);
				print_id_of(&head.id);
				print_id_of(&wanted.id);
				put_char(out, ' ');
				if (change->before)
					say(out, "R%d ", staged->similarity);
			}
			put_text(out, change->path);
			if (change->before) {
				put_char(out, is_z ? 0 : '\t');
				put_text(out, change->before);
			}
			put_char(out, end);
		}
	}
}

static void print_branch_header(int is_z)
{
	char end = is_z ? 0 : '\n';
	git_commit *commit = find_head();
	say(out, "# branch.oid %s%c", commit ? git_oid_tostr_s(git_commit_id(commit)) : "(initial)", end);
	git_reference *head;
	if (git_repository_head_detached(repository) == 1) {
		say(out, "# branch.head (detached)%c", end);
		return;
	}
	check(git_reference_lookup(&head, repository, "HEAD"));
	const char *name = git_reference_symbolic_target(head);
	say(out, "# branch.head %s%c", strncmp(name, "refs/heads/", 11) ? name : name + 11, end);
	git_oid id;
	const char *upstream = find_upstream(name, &id);
	if (!upstream)
		return;
	say(out, "# branch.upstream %s%c", shorten(upstream), end);
	size_t ahead, behind;
	if (commit && !git_oid_is_zero(&id) && !git_graph_ahead_behind(&ahead, &behind, repository, git_commit_id(commit), &id))
		say(out, "# branch.ab +%zu -%zu%c", ahead, behind, end);
}

int run_status(arguments_t *arguments)
{
	int is_full = take_flag(arguments, "--porcelain=v2"), is_z = take_flag(arguments, "-z"), has_branch = take_flag(arguments, "--branch");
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
	size_t entries = git_status_list_entrycount(list), count = 0;
	change_t *changes = calloc(entries * 2 + 1, sizeof *changes);
	int staged = 0, unstaged = 0, unknown = 0, conflicts = 0;
	for (size_t i = 0; i < entries; i++) {
		change_t change = to_change(index, git_status_byindex(list, i));
		changes[count++] = change;
		if (change.index == 'D' && change.entry->status & GIT_STATUS_WT_NEW) { // Git forgets the file, but it is still there.
			changes[count++] = (change_t){ '?', '?', change.path, NULL, change.entry };
			unknown++;
		}
		if (change.entry->status & GIT_STATUS_CONFLICTED)
			conflicts++;
		else if (change.index == '?')
			unknown++;
		else if (change.index != '!') {
			staged += change.index != ' ';
			unstaged += change.files != ' ';
		}
	}
	if (is_full) {
		if (has_branch)
			print_branch_header(is_z);
		print_porcelain(index, changes, count, is_z);
		return 0;
	}
	if (is_z || has_branch)
		fail(129, "error: this git has -z and --branch only for git status --porcelain=v2");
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
		if (!(changes[i].entry->status & GIT_STATUS_CONFLICTED))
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

// ---- log and show

char *to_date(git_time when)
{
	time_t local = when.time + when.offset * 60;
	struct tm parts;
	char text[64], *date;
	gmtime_r(&local, &parts);
	strftime(text, sizeof text, "%a %b %e %H:%M:%S %Y", &parts);
	int offset = abs(when.offset);
	asprintf(&date, "%s %c%02d%02d", text, when.offset < 0 ? '-' : '+', offset / 60, offset % 60);
	return date;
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
	say(out, "Author: %s <%s>\nDate:   %s\n\n", author->name, author->email, to_date(author->when));
	for (const char *line = git_commit_message(commit); *line;) {
		size_t length = strcspn(line, "\n");
		say(out, length ? "    %.*s\n" : "\n", (int)length, line);
		line += length + (line[length] == '\n');
	}
}

/** An entry of a list of what a reference was before, for %gd and %gs. */
typedef struct { const char *name; size_t number; const git_reflog_entry *entry; } step_t;

static void print_person(const git_signature *person, char what)
{
	if (what == 'n' || what == 'e')
		put_text(out, what == 'n' ? person->name : person->email);
	else if (what == 't')
		say(out, "%lld", (long long)person->when.time);
	else if (what == 'd')
		put_text(out, to_date(person->when));
	else
		fail(128, "fatal: this git does not know the placeholder %%a%c or %%c%c", what, what);
}

static int hex(char digit) { return digit >= '0' && digit <= '9' ? digit - '0' : (digit | 32) >= 'a' && (digit | 32) <= 'f' ? (digit | 32) - 'a' + 10 : -1; }

static void print_formatted(git_commit *commit, const char *format, const step_t *step)
{
	for (; *format; format++) {
		if (*format != '%') {
			put_char(out, *format);
			continue;
		}
		const char *text;
		switch (*++format) {
		case '%': put_char(out, '%'); break;
		case 'n': put_char(out, '\n'); break;
		case 'x':
			if (hex(format[1]) < 0 || hex(format[2]) < 0)
				fail(128, "fatal: %%x needs two hexadecimal digits");
			put_char(out, (char)(hex(format[1]) * 16 + hex(format[2])));
			format += 2;
			break;
		case 'H': put_text(out, git_oid_tostr_s(git_commit_id(commit))); break;
		case 'h': put_text(out, short_id(git_commit_id(commit))); break;
		case 'T': put_text(out, git_oid_tostr_s(git_commit_tree_id(commit))); break;
		case 'P':
		case 'p':
			for (unsigned i = 0; i < git_commit_parentcount(commit); i++)
				say(out, "%s%s", i ? " " : "", *format == 'P' ? git_oid_tostr_s(git_commit_parent_id(commit, i)) : short_id(git_commit_parent_id(commit, i)));
			break;
		case 's': put_text(out, git_commit_summary(commit) ? git_commit_summary(commit) : ""); break;
		case 'b':
			text = git_commit_body(commit);
			say(out, text ? "%s\n" : "%s", text ? text : "");
			break;
		case 'B': put_text(out, git_commit_message(commit)); break;
		case 'a': print_person(git_commit_author(commit), *++format); break;
		case 'c': print_person(git_commit_committer(commit), *++format); break;
		case 'g':
			format++;
			if (*format != 'd' && *format != 's')
				fail(128, "fatal: this git does not know the placeholder %%g%c", *format);
			if (step && *format == 'd')
				say(out, "%s@{%zu}", step->name, step->number);
			else if (step)
				put_text(out, git_reflog_entry_message(step->entry) ? git_reflog_entry_message(step->entry) : "");
			break;
		default: fail(128, "fatal: this git does not know the placeholder %%%c", *format);
		}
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

static int log_steps(const char *name, const char *format, char end, long limit)
{
	git_reference *reference;
	git_reflog *steps;
	if (git_reference_dwim(&reference, repository, name) < 0)
		fail(128, "fatal: ambiguous argument '%s': unknown revision or path not in the working tree.", name);
	check(git_reflog_read(&steps, repository, git_reference_name(reference)));
	for (size_t i = 0; i < git_reflog_entrycount(steps) && (limit < 0 || (long)i < limit); i++) {
		step_t step = { shorten(git_reference_name(reference)), i, git_reflog_entry_byindex(steps, i) };
		git_commit *commit;
		check(git_commit_lookup(&commit, repository, git_reflog_entry_id_new(step.entry)));
		print_formatted(commit, format, &step);
		put_char(out, end);
	}
	return 0;
}

typedef struct { git_commit *commit; int is_hidden; size_t number; } start_t;
typedef struct { start_t *all; size_t count; } starts_t;

static void add_start(starts_t *starts, git_object *object, int is_hidden)
{
	git_commit *commit;
	check(git_object_peel((git_object **)&commit, object, GIT_OBJECT_COMMIT));
	starts->all = realloc(starts->all, (starts->count + 1) * sizeof *starts->all);
	starts->all[starts->count] = (start_t){ commit, is_hidden, starts->count };
	starts->count++;
}

/** The oldest first; of the same second the last first. */
static int compare_starts(const void *one, const void *two)
{
	const start_t *a = one, *b = two;
	git_time_t difference = git_commit_time(a->commit) - git_commit_time(b->commit);
	return difference ? difference < 0 ? -1 : 1 : a->number > b->number ? -1 : 1;
}

static git_revwalk *walk_from(starts_t *starts, int is_sorted)
{
	git_revwalk *walk;
	check(git_revwalk_new(&walk, repository));
	// GIT_SORT_NONE is the order of git, if the walk gets the starts by date. It puts each one before those that it has.
	// GIT_SORT_TIME alone can show a commit before its child, if they have the same second.
	check(git_revwalk_sorting(walk, is_sorted ? GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME : GIT_SORT_NONE));
	qsort(starts->all, starts->count, sizeof *starts->all, compare_starts);
	for (size_t i = 0; i < starts->count; i++) {
		const git_oid *id = git_commit_id(starts->all[i].commit);
		check(starts->all[i].is_hidden ? git_revwalk_hide(walk, id) : git_revwalk_push(walk, id));
	}
	return walk;
}

static int add_reference(const char *name, void *starts)
{
	git_object *object, *commit;
	if (!git_revparse_single(&object, repository, name) && !git_object_peel(&commit, object, GIT_OBJECT_COMMIT))
		add_start(starts, commit, 0);
	return 0;
}

int run_log(arguments_t *arguments)
{
	char *format = take_value(arguments, "--format"), end = take_flag(arguments, "-z") ? 0 : '\n';
	int has_steps = take_flag(arguments, "-g") | take_flag(arguments, "--walk-reflogs"), has_input = take_flag(arguments, "--stdin"), is_separated = 0;
	int is_sorted = take_flag(arguments, "--date-order") | take_flag(arguments, "--topo-order");
	take_flag(arguments, "--no-color");
	char *pretty = take_value(arguments, "--pretty");
	if (pretty)
		format = pretty;
	if (format && (!strncmp(format, "format:", 7) || !strncmp(format, "tformat:", 8))) {
		is_separated = *format == 'f';
		format = strchr(format, ':') + 1;
	} else if (format && !strchr(format, '%'))
		fail(128, "fatal: this git does not know the format '%s'", format);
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
	if (has_steps) {
		if (!format || arguments->count > 1)
			fail(129, "usage: git log -g --format=<format> [-n <number>] [<reference>]");
		return log_steps(arguments->count ? arguments->values[0] : "HEAD", format, end, limit);
	}
	starts_t starts = { 0 };
	while (first < arguments->count && (separator < 0 || first < separator)) {
		char *revision = arguments->values[first];
		git_object *object;
		git_revspec range;
		if (strstr(revision, "..") && !git_revparse(&range, repository, revision)) {
			if (range.flags & GIT_REVSPEC_MERGE_BASE)
				fail(128, "fatal: this git has no log of '%s', only of a range with two dots", revision);
			add_start(&starts, range.from, 1);
			add_start(&starts, range.to, 0);
		} else if (!git_revparse_single(&object, repository, *revision == '^' ? revision + 1 : revision)) {
			add_start(&starts, object, *revision == '^');
		} else {
			if (separator >= 0 || !exists(to_full_path(revision)))
				fail(128, "fatal: ambiguous argument '%s': unknown revision or path not in the working tree.", revision);
			break;
		}
		first++;
	}
	if (all)
		check(git_reference_foreach_name(repository, add_reference, &starts));
	if (all && find_head())
		add_start(&starts, (git_object *)find_head(), 0);
	int has_start = first || all;
	if (has_input) {
		size_t length;
		for (char *state, *line = strtok_r(read_input(&length), "\r\n", &state); line; line = strtok_r(NULL, "\r\n", &state)) {
			git_object *object;
			if (git_revparse_single(&object, repository, *line == '^' ? line + 1 : line) < 0)
				fail(128, "fatal: bad revision '%s'", line);
			add_start(&starts, object, *line == '^');
			has_start = 1;
		}
	}
	if (!has_start) {
		if (!find_head())
			fail(128, "fatal: your current branch does not have any commits yet");
		add_start(&starts, (git_object *)find_head(), 0);
	}
	git_strarray paths = to_paths(arguments, first);
	int is_limited = limit < 0 && is_terminal;
	if (is_limited)
		limit = MOST_IN_TERMINAL; // There is no pager.
	git_oid id;
	git_revwalk *walk = walk_from(&starts, is_sorted);
	for (long shown = 0; !git_revwalk_next(&id, walk);) {
		git_commit *commit;
		check(git_commit_lookup(&commit, repository, &id));
		if (!paths.count || has_changed(commit, paths)) {
			if (shown++ == limit) {
				if (is_limited)
					say(err, "(The latest %d commits. git log -n <number> shows more.)\n", MOST_IN_TERMINAL);
				break;
			}
			if (shown > 1 && (format ? is_separated : !is_short))
				put_char(out, format ? end : '\n');
			if (format) {
				print_formatted(commit, format, NULL);
				if (!is_separated)
					put_char(out, end);
			} else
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
		put_text(out, to_date(tagger->when));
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

/** A line for each object that the input names. */
static int check_objects(const char *format)
{
	size_t length;
	git_odb *database;
	check(git_repository_odb(&database, repository));
	for (char *state, *line = strtok_r(read_input(&length), "\r\n", &state); line; line = strtok_r(NULL, "\r\n", &state)) {
		git_object *object;
		if (git_revparse_single(&object, repository, line) < 0) {
			say(out, "%s missing\n", line);
			continue;
		}
		size_t size;
		git_object_t type;
		check(git_odb_read_header(&size, &type, database, git_object_id(object)));
		for (const char *at = format; *at; at++) {
			static const char *names[] = { "%(objectname)", "%(objecttype)", "%(objectsize)" };
			int name = 0;
			while (name < 3 && strncmp(at, names[name], strlen(names[name])))
				name++;
			if (name == 3) {
				if (at[0] == '%' && at[1] == '(')
					fail(128, "fatal: this git does not know the field '%s'", at);
				put_char(out, *at);
				continue;
			}
			if (name == 2)
				say(out, "%zu", size);
			else
				put_text(out, name ? git_object_type2string(type) : git_oid_tostr_s(git_object_id(object)));
			at += strlen(names[name]) - 1;
		}
		put_char(out, '\n');
		git_object_free(object);
	}
	git_odb_free(database);
	return 0;
}

int run_cat_file(arguments_t *arguments)
{
	char *format = NULL;
	for (int i = 0; i < arguments->separator && !format; i++) {
		if (!strncmp(arguments->values[i], "--batch-check=", 14))
			format = take_value(arguments, "--batch-check");
		else if (take_flag(arguments, "--batch-check"))
			format = "%(objectname) %(objecttype) %(objectsize)";
	}
	if (format) {
		end_options(arguments);
		return check_objects(format);
	}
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
	int is_unmerged = take_flag(arguments, "-u") | take_flag(arguments, "--unmerged"), has_ids = take_flag(arguments, "-s") | take_flag(arguments, "--stage") | is_unmerged;
	char end = take_flag(arguments, "-z") ? 0 : '\n';
	end_options(arguments);
	git_strarray paths = to_paths(arguments, 0);
	git_index *index;
	check(git_repository_index(&index, repository));
	for (size_t i = 0; i < git_index_entrycount(index); i++) {
		const git_index_entry *entry = git_index_get_byindex(index, i);
		int is_wanted = !paths.count;
		if (is_unmerged && !git_index_entry_stage(entry))
			continue;
		for (size_t n = 0; n < paths.count && !is_wanted; n++) {
			size_t length = strlen(paths.strings[n]);
			is_wanted = !strncmp(entry->path, paths.strings[n], length) && (!entry->path[length] || entry->path[length] == '/');
		}
		if (!is_wanted)
			continue;
		if (has_ids)
			say(out, "%06o %s %d\t", entry->mode, git_oid_tostr_s(&entry->id), git_index_entry_stage(entry));
		say(out, "%s%c", entry->path, end);
	}
	return 0;
}

int run_rev_parse(arguments_t *arguments)
{
	int has_name = take_flag(arguments, "--abbrev-ref") | take_flag(arguments, "--abbrev-ref=strict") | take_flag(arguments, "--abbrev-ref=loose");
	int is_short = take_flag(arguments, "--short"), is_test = take_flag(arguments, "--verify") && is_quiet;
	char *form = take_value(arguments, "--path-format");
	if (form && strcmp(form, "absolute"))
		fail(129, "error: this git gives only full paths");
	const char *git = git_repository_path(repository), *common = git_repository_commondir(repository), *root = git_repository_workdir(repository);
	for (int i = 0; i < arguments->count; i++) { // The answers come in this order.
		const char *question = arguments->values[i];
		git_reference *reference;
		git_object *object;
		if (!strcmp(question, "--show-toplevel") || !strcmp(question, "--show-prefix")) {
			if (!root)
				fail(128, "fatal: this operation must be run in a work tree");
			const char *folder = to_repository_path(".");
			if (question[7] == 't')
				say(out, "%.*s\n", (int)strlen(root) - 1, root);
			else
				say(out, "%s%s\n", folder, *folder ? "/" : "");
		} else if (!strcmp(question, "--git-dir") || !strcmp(question, "--absolute-git-dir"))
			say(out, "%.*s\n", (int)strlen(git) - 1, git);
		else if (!strcmp(question, "--git-common-dir"))
			say(out, "%.*s\n", (int)strlen(common) - (common[strlen(common) - 1] == '/'), common);
		else if (!strcmp(question, "--is-inside-work-tree"))
			say(out, "%s\n", root ? "true" : "false");
		else if (!strcmp(question, "--"))
			continue;
		else if (question[0] == '-')
			fail(129, "error: option `%s' is not known here", question);
		else if (has_name && !git_reference_dwim(&reference, repository, question) && !git_reference_resolve(&reference, reference))
			say(out, "%s\n", git_repository_head_detached(repository) == 1 && !strcmp(question, "HEAD") ? "HEAD" : shorten(git_reference_name(reference)));
		else {
			if (is_test && git_revparse_single(&object, repository, question) < 0)
				return 1;
			object = find_object(question, GIT_OBJECT_ANY);
			say(out, "%s\n", is_short ? short_id(git_object_id(object)) : git_oid_tostr_s(git_object_id(object)));
		}
	}
	return 0;
}
