// The commands that work with other repositories, and merge.
#include "git.h"
#include <stdlib.h>
#include <string.h>

static char current_name[600];

static void show_progress(const char *phase, size_t done, size_t total, size_t bytes)
{
	static double last;
	static const char *last_phase;
	double time = now();
	if (done < total && last_phase == phase && time - last < 100)
		return;
	last = time;
	last_phase = phase;
	host_progress(current_name, phase, done, total, bytes);
}

static int on_transfer(const git_indexer_progress *progress, void *_)
{
	if (progress->received_objects < progress->total_objects || !progress->total_deltas)
		show_progress("receive", progress->received_objects, progress->total_objects, progress->received_bytes);
	else
		show_progress("resolve", progress->indexed_deltas, progress->total_deltas, progress->received_bytes);
	return host_is_cancelled() ? GIT_EUSER : 0;
}

static void on_file(const char *path, size_t done, size_t total, void *_)
{
	if (total)
		show_progress("files", done, total, 0);
}

static int on_sent(unsigned done, unsigned total, size_t bytes, void *_)
{
	show_progress("send", done, total, bytes);
	return host_is_cancelled() ? GIT_EUSER : 0;
}

void init_fetch(git_fetch_options *options)
{
	check(git_fetch_options_init(options, GIT_FETCH_OPTIONS_VERSION));
	options->callbacks.transfer_progress = on_transfer;
}

void init_checkout(git_checkout_options *options, unsigned strategy)
{
	check(git_checkout_options_init(options, GIT_CHECKOUT_OPTIONS_VERSION));
	options->checkout_strategy = strategy;
	options->progress_cb = on_file;
}

static const char *last_error(void)
{
	const git_error *error = git_error_last();
	return error && error->message ? error->message : "unknown error";
}

// ---- Submodules

typedef struct { int is_recursive, adds_new, failed; char **names; int count; } submodules_t;

static int update_submodule(git_submodule *found, const char *name, void *data)
{
	submodules_t *wanted = data;
	git_repository *owner = git_submodule_owner(found), *below;
	git_submodule *submodule;
	int is_wanted = !wanted->count;
	for (int i = 0; i < wanted->count; i++)
		is_wanted |= !strcmp(wanted->names[i], name) || !strcmp(wanted->names[i], git_submodule_path(found));
	if (!is_wanted)
		return 0;
	check(git_submodule_lookup(&submodule, owner, name));
	snprintf(current_name, sizeof current_name, "%s", name);
	git_submodule_update_options options = GIT_SUBMODULE_UPDATE_OPTIONS_INIT;
	init_fetch(&options.fetch_opts);
	init_checkout(&options.checkout_opts, GIT_CHECKOUT_SAFE);
	options.fetch_opts.depth = 0; // The commit that is wanted need not be a branch's last one.
	int result = git_submodule_update(submodule, wanted->adds_new, &options);
	if (result < 0 && !wanted->adds_new && !git_submodule_wd_id(submodule)) {
		git_submodule_free(submodule); // Nobody has asked for it.
		return 0;
	}
	if (result < 0) { // The rest is still of use, for instance without a private submodule.
		say(err, "error: submodule '%s' from %s: %s\n", name, git_submodule_url(submodule), last_error());
		wanted->failed++;
	} else if (git_submodule_wd_id(submodule)) {
		say(out, "Submodule path '%s': checked out '%s'\n", git_submodule_path(submodule), git_oid_tostr_s(git_submodule_wd_id(submodule)));
		if (wanted->is_recursive && !git_submodule_open(&below, submodule)) {
			submodules_t all = { 1, wanted->adds_new };
			git_submodule_foreach(below, update_submodule, &all);
			wanted->failed += all.failed;
			git_repository_free(below);
		}
	}
	git_submodule_free(submodule);
	return 0;
}

static int print_submodule(git_submodule *submodule, const char *name, void *_)
{
	const git_oid *head = git_submodule_head_id(submodule), *files = git_submodule_wd_id(submodule);
	say(out, "%c%s %s\n", !files ? '-' : head && !git_oid_equal(head, files) ? '+' : ' ', git_oid_tostr_s(files ? files : head), git_submodule_path(submodule));
	return 0;
}

int run_submodule(arguments_t *arguments)
{
	submodules_t wanted = { take_flag(arguments, "--recursive"), take_flag(arguments, "--init") };
	end_options(arguments);
	const char *action = arguments->count ? arguments->values[0] : "status";
	if (!strcmp(action, "status"))
		return check(git_submodule_foreach(repository, print_submodule, NULL));
	if (strcmp(action, "update"))
		fail(1, "error: git submodule has only status and update here");
	wanted.names = arguments->values + 1;
	wanted.count = arguments->count - 1;
	check(git_submodule_foreach(repository, update_submodule, &wanted));
	return wanted.failed > 0;
}

// ---- clone

int run_clone(arguments_t *arguments)
{
	int is_recursive = take_flag(arguments, "--recurse-submodules") | take_flag(arguments, "--recursive");
	char *branch = take_value(arguments, "-b"), *depth = take_value(arguments, "--depth");
	if (!branch)
		branch = take_value(arguments, "--branch");
	end_options(arguments);
	if (arguments->count < 1 || arguments->count > 2)
		fail(129, "usage: git clone [--recurse-submodules] [-b <branch>] [--depth <number>] <address> [<folder>]");
	const char *address = arguments->values[0];
	char *name = strdup(address);
	for (size_t length = strlen(name); length && name[length - 1] == '/';)
		name[--length] = 0;
	name = strrchr(name, '/') ? strrchr(name, '/') + 1 : name;
	if (strlen(name) > 4 && !strcmp(name + strlen(name) - 4, ".git"))
		name[strlen(name) - 4] = 0;
	const char *folder = arguments->count > 1 ? arguments->values[1] : name;
	snprintf(current_name, sizeof current_name, "%s", name);
	NOTE("Cloning into '%s'...\n", folder);
	git_clone_options options = GIT_CLONE_OPTIONS_INIT;
	init_fetch(&options.fetch_opts);
	init_checkout(&options.checkout_opts, GIT_CHECKOUT_SAFE);
	options.fetch_opts.depth = depth ? atoi(depth) : 0;
	options.checkout_branch = branch;
	git_repository_free(repository); // Of a folder above.
	repository = NULL;
	check(git_clone(&repository, address, to_full_path(folder), &options));
	if (!is_recursive)
		return 0;
	submodules_t all = { 1, 1 };
	check(git_submodule_foreach(repository, update_submodule, &all));
	return 0;
}

// ---- merge

void print_conflicts(git_index *index, const char *our_name, const char *their_name)
{
	git_index_conflict_iterator *conflicts;
	const git_index_entry *base, *ours, *theirs;
	check(git_index_conflict_iterator_new(&conflicts, index));
	while (!git_index_conflict_next(&base, &ours, &theirs, conflicts)) {
		const char *path = ours ? ours->path : theirs ? theirs->path : base->path;
		if (base && !ours != !theirs)
			say(out, "CONFLICT (modify/delete): %s deleted in %s and modified in %s.  Version %s of %s left in tree.\n", path,
				ours ? their_name : our_name, ours ? our_name : their_name, ours ? our_name : their_name, path);
		else
			say(out, "CONFLICT (%s): Merge conflict in %s\n", base && ours ? "content" : "add/add", path);
	}
}

typedef enum { MERGE_USUAL, MERGE_ONLY_FORWARD, MERGE_NO_FORWARD, MERGE_SQUASH } merge_t;

/** For the next commit's message: what is put together in it. */
static void write_squash_message(const git_oid *from, const git_oid *without)
{
	git_revwalk *walk;
	char *text = strdup("Squashed commit of the following:\n"), *file;
	check(git_revwalk_new(&walk, repository));
	check(git_revwalk_push(walk, from));
	check(git_revwalk_hide(walk, without));
	for (git_oid id; !git_revwalk_next(&id, walk);) {
		git_commit *commit;
		char *longer;
		check(git_commit_lookup(&commit, repository, &id));
		const git_signature *author = git_commit_author(commit);
		asprintf(&longer, "%s\ncommit %s\nAuthor: %s <%s>\nDate:   %s\n\n", text, git_oid_tostr_s(&id), author->name, author->email, to_date(author->when));
		text = longer;
		for (const char *line = git_commit_message(commit); *line;) {
			size_t length = strcspn(line, "\n");
			asprintf(&longer, length ? "%s    %.*s\n" : "%s\n", text, (int)length, line);
			text = longer;
			line += length + (line[length] == '\n');
		}
	}
	asprintf(&file, "%sSQUASH_MSG", git_repository_path(repository));
	write_file(file, text);
}

/** Takes back what a merge has done, but not the user's other changes. */
static int abort_merge(void)
{
	git_index *index;
	git_tree *tree;
	git_diff *diff;
	git_commit *head = find_head();
	check(git_repository_index(&index, repository));
	check(git_commit_tree(&tree, head));
	check(git_diff_tree_to_index(&diff, repository, tree, index, NULL));
	size_t count = git_diff_num_deltas(diff);
	git_strarray paths = { calloc(count + 1, sizeof(char *)), count };
	for (size_t i = 0; i < count; i++) {
		const git_diff_delta *delta = git_diff_get_delta(diff, i);
		paths.strings[i] = strdup(delta->old_file.path ? delta->old_file.path : delta->new_file.path);
	}
	if (count) { // No paths would be all of them.
		git_checkout_options options;
		init_checkout(&options, GIT_CHECKOUT_FORCE | GIT_CHECKOUT_DISABLE_PATHSPEC_MATCH);
		options.paths = paths;
		check(git_checkout_tree(repository, (git_object *)head, &options));
		is_literal = 1;
		reset_paths(head, paths);
	}
	end_operation();
	return 0;
}

static int merge(git_annotated_commit *theirs, const char *their_name, const char *message, merge_t how)
{
	git_merge_analysis_t analysis;
	git_merge_preference_t preference;
	const git_oid *id = git_annotated_commit_id(theirs);
	git_reference *head;
	git_commit *commit;
	git_diff *diff;
	git_tree *before = NULL, *after;
	if (git_repository_state(repository) != GIT_REPOSITORY_STATE_NONE)
		fail(128, "fatal: You have not concluded your merge (MERGE_HEAD exists).\nPlease, commit your changes before you merge.");
	check(git_merge_analysis(&analysis, &preference, repository, (const git_annotated_commit **)&theirs, 1));
	if (analysis & GIT_MERGE_ANALYSIS_UP_TO_DATE) {
		say(out, "Already up to date.\n");
		return 0;
	}
	check(git_commit_lookup(&commit, repository, id));
	check(git_commit_tree(&after, commit));
	git_commit *ours = find_head();
	if (ours)
		check(git_commit_tree(&before, ours));
	if (analysis & GIT_MERGE_ANALYSIS_UNBORN || (analysis & GIT_MERGE_ANALYSIS_FASTFORWARD && how < MERGE_NO_FORWARD)) {
		check_out_commit(commit);
		if (ours) {
			check(git_repository_head(&head, repository));
			if (!is_quiet)
				say(out, "Updating %s..%s\nFast-forward\n", short_id(git_commit_id(ours)), short_id(id));
			if (git_repository_head_detached(repository) == 1)
				check(git_repository_set_head_detached(repository, id));
			else
				check(git_reference_set_target(&head, head, id, "merge: Fast-forward"));
		} else {
			check(git_reference_lookup(&head, repository, "HEAD"));
			check(git_reference_create(&head, repository, git_reference_symbolic_target(head), id, 0, "merge: Fast-forward"));
		}
	} else {
		if (how == MERGE_ONLY_FORWARD)
			fail(128, "fatal: Not possible to fast-forward, aborting.");
		git_signature *signature = find_signature(); // Before anything changes.
		git_merge_options options = GIT_MERGE_OPTIONS_INIT;
		git_checkout_options files;
		init_checkout(&files, GIT_CHECKOUT_SAFE | GIT_CHECKOUT_ALLOW_CONFLICTS);
		int result = git_merge(repository, (const git_annotated_commit **)&theirs, 1, &options, &files);
		if (result == GIT_ECONFLICT || result == GIT_EUNCOMMITTED) {
			git_repository_state_cleanup(repository);
			fail(1, "error: Your local changes to files would be overwritten by merge.\nPlease commit your changes before you merge.\nAborting");
		}
		check(result);
		if (how == MERGE_SQUASH) {
			git_index *index;
			check(git_repository_index(&index, repository));
			check(git_repository_state_cleanup(repository));
			write_squash_message(id, git_commit_id(ours));
			if (!is_quiet)
				say(out, "Squash commit -- not updating HEAD\n");
			if (!git_index_has_conflicts(index)) {
				if (!is_quiet)
					say(err, "Automatic merge went well; stopped before committing as requested\n");
				return 0;
			}
			print_conflicts(index, "HEAD", their_name);
			say(out, "Automatic merge failed; fix conflicts and then commit the result.\n");
			return 1;
		}
		char *path;
		asprintf(&path, "%sMERGE_MSG", git_repository_path(repository));
		git_index *index;
		git_oid tree;
		char *full;
		asprintf(&full, "%s\n", message);
		write_file(path, full);
		check(git_repository_index(&index, repository));
		if (git_index_has_conflicts(index)) {
			print_conflicts(index, "HEAD", their_name);
			say(out, "Automatic merge failed; fix conflicts and then commit the result.\n");
			return 1;
		}
		check(git_index_write_tree(&tree, index));
		check(git_tree_lookup(&after, repository, &tree));
		git_oid merged;
		check(git_commit_create(&merged, repository, "HEAD", signature, signature, NULL, full, after, 2, (const git_commit *[]){ ours, commit }));
		check(git_repository_state_cleanup(repository));
		if (!is_quiet)
			say(out, "Merge made by the 'ort' strategy.\n");
	}
	if (is_quiet)
		return 0;
	check(git_diff_tree_to_tree(&diff, repository, before, after, NULL));
	print_diff_as(diff, &(diff_format_t){ .has_stat = 1, .has_summary = 1, .has_renames = 1 });
	return 0;
}

int run_merge(arguments_t *arguments)
{
	int abort = take_flag(arguments, "--abort");
	merge_t how = take_flag(arguments, "--ff-only") ? MERGE_ONLY_FORWARD : take_flag(arguments, "--no-ff") ? MERGE_NO_FORWARD : take_flag(arguments, "--squash") ? MERGE_SQUASH : MERGE_USUAL;
	take_flag(arguments, "--no-edit");
	take_flag(arguments, "--ff");
	char *message = take_value(arguments, "-m");
	end_options(arguments);
	if (abort) {
		if (git_repository_state(repository) != GIT_REPOSITORY_STATE_MERGE)
			fail(128, "fatal: There is no merge to abort (MERGE_HEAD missing).");
		return abort_merge();
	}
	if (arguments->count != 1)
		fail(129, "usage: git merge [--ff-only | --no-ff | --squash] [-m <message>] <branch>");
	git_annotated_commit *theirs;
	git_reference *branch = NULL; // Its name appears in the marks of a conflict.
	if (git_reference_dwim(&branch, repository, arguments->values[0]) < 0 || git_annotated_commit_from_ref(&theirs, repository, branch) < 0)
		theirs = NULL;
	if (!theirs && git_annotated_commit_from_revspec(&theirs, repository, arguments->values[0]) < 0)
		fail(1, "merge: %s - not something we can merge", arguments->values[0]);
	if (!message) {
		git_reference *head;
		const char *kind = !branch || git_reference_is_branch(branch) ? "branch" : git_reference_is_remote(branch) ? "remote-tracking branch" : git_reference_is_tag(branch) ? "tag" : "commit";
		const char *into = "";
		if (!git_repository_head(&head, repository))
			into = git_repository_head_detached(repository) == 1 ? "HEAD" : git_reference_shorthand(head);
		if (!branch)
			kind = "commit";
		int is_main = !*into || !strcmp(into, "main") || !strcmp(into, "master");
		asprintf(&message, "Merge %s '%s'%s%s", kind, arguments->values[0], is_main ? "" : " into ", is_main ? "" : into);
	}
	return merge(theirs, arguments->values[0], message, how);
}

// ---- fetch and pull

static git_remote *find_remote(const char *name)
{
	git_remote *remote;
	if (git_remote_lookup(&remote, repository, name) < 0)
		fail(128, "fatal: '%s' does not appear to be a git repository", name);
	return remote;
}

/** The remote of the current branch, or "origin". */
static const char *usual_remote(void)
{
	git_reference *head;
	git_buf name = GIT_BUF_INIT;
	if (!git_repository_head(&head, repository) && !git_branch_upstream_remote(&name, repository, git_reference_name(head)))
		return name.ptr;
	return "origin";
}

/** Tags that the remote has elsewhere. */
typedef struct moved { struct moved *next; char *name; git_oid before; } moved_t;
static moved_t *moved_tags;
static int is_header_shown, may_move_tags;
static const char *fetched_url;

static int on_updated(const char *name, const git_oid *before, const git_oid *after, void *_)
{
	const char *shown = strncmp(name, "refs/remotes/", 13) ? strncmp(name, "refs/tags/", 10) ? name : name + 10 : name + 13;
	int is_tag = !strncmp(name, "refs/tags/", 10);
	if (!is_header_shown++)
		NOTE("From %s\n", fetched_url);
	if (is_tag && !git_oid_is_zero(before) && !git_oid_is_zero(after)) {
		if (may_move_tags) {
			NOTE(" t %-18s %s -> %s\n", "[tag update]", shown, shown);
			return 0;
		}
		moved_t *moved = malloc(sizeof *moved);
		*moved = (moved_t){ moved_tags, strdup(name), *before };
		moved_tags = moved;
		say(err, " ! %-18s %s -> %s  (would clobber existing tag)\n", "[rejected]", shown, shown);
	} else if (is_tag && git_oid_is_zero(before))
		NOTE(" * %-18s %s -> %s\n", "[new tag]", shown, shown);
	else if (git_oid_is_zero(before))
		NOTE(" * %-18s %s\n", "[new]", shown);
	else if (git_oid_is_zero(after))
		NOTE(" - %-18s %s\n", "[deleted]", shown);
	else
		NOTE("   %s..%s   %s\n", short_id(before), short_id(after), shown);
	return 0;
}

typedef struct { int prune, force; git_remote_autotag_option_t tags; } fetch_t;

/** Gives 1 if the remote has other commits for tags that are here. libgit2 moves the tags; they are put back. */
static int fetch(git_remote *remote, fetch_t how, git_strarray *references)
{
	git_strarray all = { 0 };
	int count = references ? (int)references->count : 0;
	if (how.tags == GIT_REMOTE_DOWNLOAD_TAGS_ALL) { // Besides what is usual.
		git_strarray usual = { 0 };
		if (!references)
			check(git_remote_get_fetch_refspecs(&usual, remote));
		git_strarray *first = references ? references : &usual;
		all.strings = calloc(first->count + 1, sizeof(char *));
		for (size_t i = 0; i < first->count; i++)
			all.strings[all.count++] = first->strings[i];
		all.strings[all.count++] = "refs/tags/*:refs/tags/*";
		references = &all;
		how.tags = GIT_REMOTE_DOWNLOAD_TAGS_NONE;
	}
	may_move_tags = how.force;
	for (int i = 0; i < count; i++)
		may_move_tags |= references->strings[i][0] == '+';
	moved_tags = NULL;
	git_fetch_options options;
	init_fetch(&options);
	options.callbacks.update_tips = on_updated;
	options.download_tags = how.tags;
	options.prune = how.prune ? GIT_FETCH_PRUNE : GIT_FETCH_PRUNE_UNSPECIFIED;
	is_header_shown = 0;
	fetched_url = git_remote_url(remote);
	snprintf(current_name, sizeof current_name, "%s", git_remote_name(remote));
	check(git_remote_fetch(remote, references, &options, NULL));
	for (moved_t *moved = moved_tags; moved; moved = moved->next) {
		git_reference *tag;
		check(git_reference_create(&tag, repository, moved->name, &moved->before, 1, NULL));
	}
	return moved_tags != NULL;
}

int run_fetch(arguments_t *arguments)
{
	int all = take_flag(arguments, "--all"), code = 0;
	fetch_t how = { take_flag(arguments, "-p") | take_flag(arguments, "--prune"), take_flag(arguments, "-f") | take_flag(arguments, "--force") };
	if (take_flag(arguments, "-t") | take_flag(arguments, "--tags"))
		how.tags = GIT_REMOTE_DOWNLOAD_TAGS_ALL;
	else if (take_flag(arguments, "-n") | take_flag(arguments, "--no-tags"))
		how.tags = GIT_REMOTE_DOWNLOAD_TAGS_NONE;
	end_options(arguments);
	if (all) {
		git_strarray names;
		check(git_remote_list(&names, repository));
		for (size_t i = 0; i < names.count; i++)
			code |= fetch(find_remote(names.strings[i]), how, NULL);
		return code;
	}
	git_strarray references = { arguments->values + 1, arguments->count > 1 ? arguments->count - 1 : 0 };
	return fetch(find_remote(arguments->count ? arguments->values[0] : usual_remote()), how, references.count ? &references : NULL);
}

int run_pull(arguments_t *arguments)
{
	int only_forward = take_flag(arguments, "--ff-only");
	take_flag(arguments, "--no-rebase");
	take_flag(arguments, "--no-edit");
	take_flag(arguments, "--ff");
	for (int i = 0; i < arguments->separator; i++) {
		const char *option = arguments->values[i];
		if (!strcmp(option, "-r") || !strcmp(option, "--rebase") || (!strncmp(option, "--rebase=", 9) && strcmp(option + 9, "false")))
			fail(1, "error: the built-in git cannot do this: it has no rebase.");
	}
	take_flag(arguments, "--rebase=false");
	end_options(arguments);
	git_reference *head, *upstream;
	git_annotated_commit *theirs;
	char full[600], *message;
	if (git_repository_head_detached(repository) == 1 && arguments->count < 2)
		fail(1, "You are not currently on a branch.\nPlease specify which branch you want to merge with: git pull <remote> <branch>");
	const char *remote_name = arguments->count ? arguments->values[0] : usual_remote();
	git_remote *remote = find_remote(remote_name);
	fetch(remote, (fetch_t){ 0 }, NULL);
	if (arguments->count > 1) {
		snprintf(full, sizeof full, "refs/remotes/%s/%s", remote_name, arguments->values[1]);
		if (git_reference_lookup(&upstream, repository, full) < 0)
			fail(1, "fatal: couldn't find remote ref %s", arguments->values[1]);
	} else {
		check(git_reference_lookup(&head, repository, "HEAD"));
		git_buf name = GIT_BUF_INIT;
		if (git_branch_upstream_name(&name, repository, git_reference_symbolic_target(head)) < 0 || git_reference_lookup(&upstream, repository, name.ptr) < 0)
			fail(1, "There is no tracking information for the current branch.\nPlease specify which branch you want to merge with: git pull <remote> <branch>");
	}
	check(git_annotated_commit_from_ref(&theirs, repository, upstream));
	asprintf(&message, "Merge branch '%s' of %s", git_reference_shorthand(upstream) + strlen(remote_name) + 1, git_remote_url(remote));
	return merge(theirs, git_oid_tostr_s(git_annotated_commit_id(theirs)), message, only_forward ? MERGE_ONLY_FORWARD : MERGE_USUAL);
}

// ---- push

static int rejected;

static int on_pushed(const char *name, const char *reason, void *_)
{
	if (reason) {
		rejected = 1;
		say(err, " ! [remote rejected] %s (%s)\n", name + (!strncmp(name, "refs/heads/", 11) ? 11 : !strncmp(name, "refs/tags/", 10) ? 10 : 0), reason);
	}
	return 0;
}

static int on_message(const char *text, int length, void *_)
{
	say(err, "remote: %.*s", length, text);
	if (length && text[length - 1] != '\n')
		put_char(err, '\n');
	return 0;
}

/** What the remote has under this name, or NULL. The list lasts until something is pushed. */
static const git_oid *find_at_remote(git_remote *remote, const char *name)
{
	const git_remote_head **heads;
	size_t count;
	check(git_remote_ls(&heads, &count, remote));
	for (size_t i = 0; i < count; i++) {
		if (!strcmp(heads[i]->name, name))
			return &heads[i]->oid;
	}
	return NULL;
}

static int delete_at_remote(git_remote *remote, const char *name, const git_push_options *options)
{
	char *branch, *tag, *reference;
	asprintf(&branch, "refs/heads/%s", name);
	asprintf(&tag, "refs/tags/%s", name);
	check(git_remote_connect(remote, GIT_DIRECTION_PUSH, &options->callbacks, NULL, NULL));
	int is_branch = find_at_remote(remote, branch) != NULL, is_tag = find_at_remote(remote, tag) != NULL;
	if (is_branch && is_tag)
		fail(1, "error: dst refspec %s matches more than one\nerror: failed to push some refs to '%s'", name, git_remote_url(remote));
	const char *full = is_branch ? branch : is_tag ? tag : !strncmp(name, "refs/", 5) && find_at_remote(remote, name) ? name : NULL;
	if (!full)
		fail(1, "error: unable to delete '%s': remote ref does not exist\nerror: failed to push some refs to '%s'", name, git_remote_url(remote));
	asprintf(&reference, ":%s", full);
	check(git_remote_push(remote, &(git_strarray){ &reference, 1 }, options));
	if (!rejected)
		NOTE("To %s\n - [deleted]         %s\n", git_remote_url(remote), name);
	return rejected;
}

/** The names are those of tags that are here. A tag that the remote has elsewhere stays there without force. */
static int push_tags(git_remote *remote, git_strarray names, int force, const git_push_options *options)
{
	git_strarray references = { calloc(names.count + 1, sizeof(char *)), 0 };
	char *text = strdup("");
	int refused = 0;
	check(git_remote_connect(remote, GIT_DIRECTION_PUSH, &options->callbacks, NULL, NULL));
	for (size_t i = 0; i < names.count; i++) {
		char *name = names.strings[i], *full, *line;
		git_oid id;
		asprintf(&full, "refs/tags/%s", name);
		check(git_reference_name_to_id(&id, repository, full));
		const git_oid *before = find_at_remote(remote, full);
		if (before && git_oid_equal(before, &id))
			continue;
		if (before && !force) {
			asprintf(&line, "%s ! [rejected]        %s -> %s (already exists)\n", text, name, name);
			refused = 1;
		} else {
			if (before)
				asprintf(&line, "%s + %s...%s %s -> %s (forced update)\n", text, short_id(before), short_id(&id), name, name);
			else
				asprintf(&line, "%s * [new tag]         %s -> %s\n", text, name, name);
			asprintf(&references.strings[references.count++], "%s%s:%s", force ? "+" : "", full, full);
		}
		text = line;
	}
	if (references.count)
		check(git_remote_push(remote, &references, options));
	else
		check(git_remote_disconnect(remote));
	if (rejected)
		return 1;
	if (refused)
		fail(1, "To %s\n%serror: failed to push some refs to '%s'\nhint: Updates were rejected because the tag already exists in the remote.", git_remote_url(remote), text, git_remote_url(remote));
	if (*text)
		NOTE("To %s\n%s", git_remote_url(remote), text);
	else
		NOTE("Everything up-to-date\n");
	return 0;
}

/** --force-with-lease: the remote must have what was last seen there. */
static int is_careful;

static int push_branch(git_remote *remote, char *given, int force, int track, git_push_options *options);

static int push_one(git_remote *remote, char *given, int force, int track, git_push_options *options)
{
	git_reference *found;
	char *name = given ? given + (*given == '+') : "", *full;
	int is_full = !strncmp(name, "refs/tags/", 10);
	name += is_full ? 10 : 0;
	asprintf(&full, "refs/tags/%s", name);
	int is_tag = *name && !strchr(name, ':') && !git_reference_lookup(&found, repository, full);
	if (is_tag && !is_full && !git_branch_lookup(&found, repository, name, GIT_BRANCH_LOCAL))
		fail(1, "error: src refspec %s matches more than one\nerror: failed to push some refs to '%s'", name, git_remote_url(remote));
	if (is_full && !is_tag)
		fail(1, "error: src refspec %s does not match any\nerror: failed to push some refs to '%s'", given, git_remote_url(remote));
	return is_tag ? push_tags(remote, (git_strarray){ &name, 1 }, force || *given == '+', options) : push_branch(remote, given, force, track, options);
}

int run_push(arguments_t *arguments)
{
	is_careful = take_flag(arguments, "--force-with-lease");
	int force = take_flag(arguments, "-f") | take_flag(arguments, "--force"), track = take_flag(arguments, "-u") | take_flag(arguments, "--set-upstream");
	int is_delete = take_flag(arguments, "-d") | take_flag(arguments, "--delete"), has_tags = take_flag(arguments, "--tags");
	end_options(arguments);
	if (is_delete && arguments->count != 2)
		fail(129, "usage: git push [-u] [--force | --force-with-lease] [--delete] [--tags] [<remote> [<branch or tag>...]]");
	git_remote *remote = find_remote(arguments->count ? arguments->values[0] : usual_remote());
	git_push_options options = GIT_PUSH_OPTIONS_INIT;
	options.callbacks.push_transfer_progress = on_sent;
	options.callbacks.push_update_reference = on_pushed;
	options.callbacks.sideband_progress = on_message;
	snprintf(current_name, sizeof current_name, "%s", git_remote_name(remote));
	rejected = 0;
	int code = 0;
	for (int i = 1; i < arguments->count - 1 && !code; i++) // One after the other, and the last one below.
		code = push_one(remote, arguments->values[i], force, track, &options);
	if (code)
		return code;
	char *given = arguments->count > 1 ? arguments->values[arguments->count - 1] : NULL;
	if (is_delete || (given && *given == ':' && given[1]))
		return delete_at_remote(remote, given + (*given == ':'), &options);
	if (given || !has_tags)
		code = push_one(remote, given, force, track, &options);
	if (!code && has_tags) {
		git_strarray names;
		check(git_tag_list(&names, repository));
		code = push_tags(remote, names, force, &options);
	}
	return code;
}

static int push_branch(git_remote *remote, char *given, int force, int track, git_push_options *options)
{
	const char *remote_name = git_remote_name(remote);
	git_reference *branch, *before;
	char *target = NULL, *reference;
	if (given && *given == '+') {
		force = 1;
		given++;
	}
	if (given && (target = strchr(given, ':')))
		*target++ = 0;
	if (given && !strncmp(given, "refs/heads/", 11))
		given += 11;
	if (target && !strncmp(target, "refs/heads/", 11))
		target += 11;
	if (!given || !strcmp(given, "HEAD")) {
		int result = git_repository_head(&branch, repository);
		if (result == GIT_EUNBORNBRANCH)
			fail(1, "error: there is no commit yet to push");
		check(result);
		if (git_repository_head_detached(repository) == 1 && !target)
			fail(128, "fatal: You are not currently on a branch.");
	} else if (git_branch_lookup(&branch, repository, given, GIT_BRANCH_LOCAL) < 0)
		fail(1, "error: src refspec %s does not match any branch", given);
	const char *name = git_reference_shorthand(branch);
	if (!target && !given) {
		git_reference *upstream;
		if (!git_branch_upstream(&upstream, branch))
			target = strdup(git_reference_shorthand(upstream) + strlen(remote_name) + 1);
		else if (!track)
			fail(128, "fatal: The current branch %s has no upstream branch.\nTo push the current branch and set the remote as upstream, use\n\n    git push --set-upstream origin %s\n", name, name);
	}
	if (!target)
		target = strdup(name);
	char at_remote[600];
	snprintf(at_remote, sizeof at_remote, "refs/remotes/%s/%s", remote_name, target);
	git_oid old = { 0 }, new = *git_reference_target(branch);
	int is_known = !git_reference_lookup(&before, repository, at_remote);
	if (is_known)
		old = *git_reference_target(before);
	if (is_careful && !force) {
		char *full;
		asprintf(&full, "refs/heads/%s", target);
		check(git_remote_connect(remote, GIT_DIRECTION_PUSH, &options->callbacks, NULL, NULL));
		const git_oid *there = find_at_remote(remote, full);
		if (there && !(is_known && git_oid_equal(there, &old)))
			fail(1, "To %s\n ! [rejected]        %s -> %s (stale info)\nerror: failed to push some refs to '%s'", git_remote_url(remote), name, target, git_remote_url(remote));
		force = 1; // Over this connection, whose server compares it once more.
	}
	asprintf(&reference, "%s%s:refs/heads/%s", force ? "+" : "", git_reference_name(branch), target);
	int result = git_remote_push(remote, &(git_strarray){ &reference, 1 }, options);
	if (result == GIT_ENONFASTFORWARD)
		fail(1, "To %s\n ! [rejected]        %s -> %s (fetch first)\nerror: the remote has commits that you do not have.\nhint: git pull gets them. Then push again.", git_remote_url(remote), name, target);
	check(result);
	if (rejected)
		return 1;
	if (track) {
		char shown[600];
		snprintf(shown, sizeof shown, "%s/%s", remote_name, target);
		check(git_branch_set_upstream(branch, shown));
	}
	if (is_known && git_oid_equal(&old, &new))
		NOTE("Everything up-to-date\n");
	else if (is_known)
		NOTE("To %s\n %s %s%s%s  %s -> %s\n", git_remote_url(remote), force ? "+" : " ", short_id(&old), force ? "..." : "..", short_id(&new), name, target);
	else
		NOTE("To %s\n * [new branch]      %s -> %s\n", git_remote_url(remote), name, target);
	if (track)
		say(out, "branch '%s' set up to track '%s/%s'.\n", name, remote_name, target);
	return 0;
}

// ---- remote

int run_remote(arguments_t *arguments)
{
	int verbose = take_flag(arguments, "-v");
	end_options(arguments);
	char **values = arguments->values;
	git_remote *remote;
	if (!arguments->count) {
		git_strarray names;
		check(git_remote_list(&names, repository));
		for (size_t i = 0; i < names.count; i++) {
			remote = find_remote(names.strings[i]);
			if (verbose)
				say(out, "%s\t%s (fetch)\n%s\t%s (push)\n", names.strings[i], git_remote_url(remote), names.strings[i], git_remote_pushurl(remote) ? git_remote_pushurl(remote) : git_remote_url(remote));
			else
				say(out, "%s\n", names.strings[i]);
		}
		return 0;
	}
	if (arguments->count == 3 && !strcmp(values[0], "add"))
		return check(git_remote_create(&remote, repository, values[1], values[2]));
	if (arguments->count == 3 && !strcmp(values[0], "set-url")) {
		find_remote(values[1]);
		return check(git_remote_set_url(repository, values[1], values[2]));
	}
	if (arguments->count == 2 && !strcmp(values[0], "get-url")) {
		say(out, "%s\n", git_remote_url(find_remote(values[1])));
		return 0;
	}
	if (arguments->count == 2 && (!strcmp(values[0], "remove") || !strcmp(values[0], "rm"))) {
		find_remote(values[1]);
		return check(git_remote_delete(repository, values[1]));
	}
	fail(129, "usage: git remote [-v]\n   or: git remote add <name> <address>\n   or: git remote remove <name>\n   or: git remote set-url <name> <address>");
}

int run_ls_remote(arguments_t *arguments)
{
	int tags = take_flag(arguments, "--tags") | take_flag(arguments, "-t"), branches = take_flag(arguments, "--heads") | take_flag(arguments, "--branches");
	end_options(arguments);
	if (arguments->count > 1)
		fail(129, "usage: git ls-remote [--tags] [--heads] [<remote>]");
	const char *name = arguments->count ? arguments->values[0] : usual_remote();
	git_remote *remote;
	if (strstr(name, "://"))
		check(git_remote_create_anonymous(&remote, repository, name));
	else
		remote = find_remote(name);
	const git_remote_head **heads;
	size_t count;
	check(git_remote_connect(remote, GIT_DIRECTION_FETCH, NULL, NULL, NULL));
	check(git_remote_ls(&heads, &count, remote));
	for (size_t i = 0; i < count; i++) {
		int is_tag = !strncmp(heads[i]->name, "refs/tags/", 10), is_branch = !strncmp(heads[i]->name, "refs/heads/", 11);
		if ((!tags && !branches) || (tags && is_tag) || (branches && is_branch))
			say(out, "%s\t%s\n", git_oid_tostr_s(&heads[i]->oid), heads[i]->name);
	}
	return 0;
}
