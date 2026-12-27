// The names of commits, for programs that read them.
#include "git.h"
#include <ctype.h>

const char *shorten(const char *name)
{
	static const char *rules[] = { "%s", "refs/%s", "refs/tags/%s", "refs/heads/%s", "refs/remotes/%s", "refs/remotes/%s/HEAD" };
	const char *middle = strncmp(name, "refs/", 5) ? NULL : name + 5;
	const char *last = middle ? strchr(middle, '/') : NULL;
	if (!last || (strncmp(middle, "heads/", 6) && strncmp(middle, "tags/", 5) && strncmp(middle, "remotes/", 8)))
		return middle ? middle : name;
	last++;
	for (size_t i = 0; i < sizeof rules / sizeof *rules; i++) {
		char *full;
		git_reference *other;
		asprintf(&full, rules[i], last);
		if (strcmp(full, name) && !git_reference_lookup(&other, repository, full)) {
			git_reference_free(other);
			return middle;
		}
	}
	return last;
}

const char *find_upstream(const char *branch, git_oid *id)
{
	git_buf name = GIT_BUF_INIT;
	if (strncmp(branch, "refs/heads/", 11) || git_branch_upstream_name(&name, repository, branch) < 0)
		return NULL;
	if (git_reference_name_to_id(id, repository, name.ptr) < 0)
		memset(id, 0, sizeof *id);
	return name.ptr;
}

typedef struct { const char *name, *symbolic; git_oid id, commit; int has_commit; git_object *object; } name_t;

static int compare_names(const void *a, const void *b) { return strcmp(((const name_t *)a)->name, ((const name_t *)b)->name); }
static int compare_ids(const void *a, const void *b) { return git_oid_cmp(a, b); }

/** The part after the colon, "" without one, or NULL if it is another atom. */
static const char *after(const char *atom, const char *name)
{
	size_t length = strlen(name);
	return strncmp(atom, name, length) || (atom[length] && atom[length] != ':') ? NULL : atom + length + (atom[length] == ':');
}

static void print_track(const char *branch, int has_brackets)
{
	git_oid id, upstream;
	size_t ahead, behind;
	if (!find_upstream(branch, &upstream))
		return;
	const char *open = has_brackets ? "[" : "", *close = has_brackets ? "]" : "";
	if (git_oid_is_zero(&upstream)) {
		say(out, "%sgone%s", open, close);
		return;
	}
	check(git_reference_name_to_id(&id, repository, branch));
	check(git_graph_ahead_behind(&ahead, &behind, repository, &id, &upstream));
	if (ahead && behind)
		say(out, "%sahead %zu, behind %zu%s", open, ahead, behind, close);
	else if (ahead || behind)
		say(out, "%s%s %zu%s", open, ahead ? "ahead" : "behind", ahead + behind, close);
}

static void print_atom(const char *atom, const name_t *name)
{
	const char *rest, *message = NULL;
	git_oid id;
	if (*atom == '*') {
		if (git_object_type(name->object) != GIT_OBJECT_TAG)
			return;
		git_object *target;
		check(git_tag_peel(&target, (git_tag *)name->object));
		if (!strcmp(atom, "*objectname"))
			say(out, "%s", git_oid_tostr_s(git_object_id(target)));
		else if (!strcmp(atom, "*objecttype"))
			say(out, "%s", git_object_type2string(git_object_type(target)));
		else
			fail(128, "fatal: unknown field name: %s", atom);
		return;
	}
	if ((rest = after(atom, "refname")) && (!*rest || !strcmp(rest, "short") || !strncmp(rest, "lstrip=", 7) || !strncmp(rest, "strip=", 6))) {
		const char *shown = name->name;
		if (!strcmp(rest, "short"))
			shown = shorten(shown);
		else if (*rest) {
			for (int count = atoi(strchr(rest, '=') + 1); count > 0; count--)
				shown = strchr(shown, '/') ? strchr(shown, '/') + 1 : "";
		}
		put_text(out, shown);
	} else if ((rest = after(atom, "objectname")) && (!*rest || !strcmp(rest, "short")))
		put_text(out, *rest ? short_id(&name->id) : git_oid_tostr_s(&name->id));
	else if (!strcmp(atom, "objecttype"))
		put_text(out, git_object_type2string(git_object_type(name->object)));
	else if (!strcmp(atom, "HEAD")) {
		git_reference *head;
		put_char(out, !git_reference_lookup(&head, repository, "HEAD") && git_reference_type(head) == GIT_REFERENCE_SYMBOLIC
			&& !strcmp(git_reference_symbolic_target(head), name->name) ? '*' : ' ');
	} else if (!strcmp(atom, "symref"))
		put_text(out, name->symbolic ? name->symbolic : "");
	else if ((rest = after(atom, "upstream")) && (!*rest || !strcmp(rest, "short"))) {
		const char *upstream = find_upstream(name->name, &id);
		put_text(out, !upstream ? "" : *rest ? shorten(upstream) : upstream);
	} else if (!strcmp(atom, "upstream:track") || !strcmp(atom, "upstream:track,nobracket"))
		print_track(name->name, !strchr(atom, ','));
	else if (!strcmp(atom, "contents") || !strcmp(atom, "subject") || !strcmp(atom, "contents:subject")) {
		if (git_object_type(name->object) == GIT_OBJECT_TAG)
			message = git_tag_message((git_tag *)name->object);
		else if (git_object_type(name->object) == GIT_OBJECT_COMMIT)
			message = git_commit_message((git_commit *)name->object);
		if (message)
			put(out, message, strcmp(atom, "contents") ? strcspn(message, "\n") : strlen(message));
	} else
		fail(128, "fatal: unknown field name: %s", atom);
}

static int hex(char digit) { return isdigit((unsigned char)digit) ? digit - '0' : tolower((unsigned char)digit) - 'a' + 10; }

static void print_name(const char *format, const name_t *name)
{
	for (; *format; format++) {
		if (*format != '%')
			put_char(out, *format);
		else if (format[1] == '%')
			put_char(out, *++format);
		else if (format[1] == '(') {
			const char *close = strchr(format, ')');
			if (!close)
				fail(128, "fatal: malformed format string %s", format);
			char *atom = strdup(format + 2);
			atom[close - format - 2] = 0;
			print_atom(atom, name);
			format = close;
		} else if (isxdigit((unsigned char)format[1]) && isxdigit((unsigned char)format[2])) {
			put_char(out, (char)(hex(format[1]) * 16 + hex(format[2])));
			format += 2;
		} else
			put_char(out, '%');
	}
	put_char(out, '\n');
}

int run_for_each_ref(arguments_t *arguments)
{
	char *format = take_value(arguments, "--format"), *points_at = take_value(arguments, "--points-at"), *merged = take_value(arguments, "--merged");
	end_options(arguments);
	git_oid at, *known = NULL;
	size_t known_count = 0, space = 0, count = 0, names_space = 0;
	if (points_at)
		at = *git_object_id(find_object(points_at, GIT_OBJECT_ANY));
	if (merged) { // All commits of it at once: there can be many tags.
		git_revwalk *walk;
		check(git_revwalk_new(&walk, repository));
		check(git_revwalk_push(walk, git_object_id(find_object(merged, GIT_OBJECT_COMMIT))));
		for (git_oid id; !git_revwalk_next(&id, walk);) {
			if (known_count == space)
				known = realloc(known, (space = space * 2 + 1000) * sizeof *known);
			known[known_count++] = id;
		}
		qsort(known, known_count, sizeof *known, compare_ids);
	}
	git_reference_iterator *references;
	git_reference *reference, *direct;
	name_t *names = NULL;
	check(git_reference_iterator_new(&references, repository));
	while (!git_reference_next(&reference, references)) {
		const char *full = git_reference_name(reference);
		int is_wanted = !arguments->count;
		for (int i = 0; i < arguments->count && !is_wanted; i++) {
			const char *pattern = arguments->values[i];
			size_t length = strlen(pattern);
			if (strpbrk(pattern, "*?["))
				fail(129, "error: this git knows no patterns here: %s", pattern);
			is_wanted = !strncmp(full, pattern, length) && (!full[length] || full[length] == '/' || (length && pattern[length - 1] == '/'));
		}
		name_t name = { full, git_reference_type(reference) == GIT_REFERENCE_SYMBOLIC ? git_reference_symbolic_target(reference) : NULL };
		if (!is_wanted || git_reference_resolve(&direct, reference) < 0)
			continue;
		name.id = *git_reference_target(direct);
		if (git_object_lookup(&name.object, repository, &name.id, GIT_OBJECT_ANY) < 0) {
			say(err, "warning: ignoring broken ref %s\n", full);
			continue;
		}
		git_object *commit, *target;
		if (merged && (git_object_peel(&commit, name.object, GIT_OBJECT_COMMIT) < 0 || !known_count || !bsearch(git_object_id(commit), known, known_count, sizeof *known, compare_ids)))
			continue;
		if (points_at && !git_oid_equal(&name.id, &at)
			&& (git_object_type(name.object) != GIT_OBJECT_TAG || git_tag_peel(&target, (git_tag *)name.object) < 0 || !git_oid_equal(git_object_id(target), &at)))
			continue;
		if (count == names_space)
			names = realloc(names, (names_space = names_space * 2 + 100) * sizeof *names);
		names[count++] = name;
	}
	if (count)
		qsort(names, count, sizeof *names, compare_names);
	for (size_t i = 0; i < count; i++)
		print_name(format ? format : "%(objectname) %(objecttype)\t%(refname)", &names[i]);
	return 0;
}
