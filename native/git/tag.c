// Names for single commits. How they get to other repositories is in sync.c.
#include "git.h"

static int compare(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int list_tags(arguments_t *arguments)
{
	git_strarray found;
	char **names = NULL;
	size_t count = 0;
	for (int i = 0; i < arguments->count || !i; i++) {
		check(git_tag_list_match(&found, arguments->count ? arguments->values[i] : "", repository));
		names = realloc(names, (count + found.count + 1) * sizeof *names);
		for (size_t n = 0; n < found.count; n++)
			names[count++] = found.strings[n];
	}
	qsort(names, count, sizeof *names, compare);
	for (size_t i = 0; i < count; i++) {
		if (!i || strcmp(names[i], names[i - 1])) // Two patterns can fit.
			say(out, "%s\n", names[i]);
	}
	return 0;
}

static git_reference *find_tag(const char *name)
{
	char full[1100];
	git_reference *tag;
	snprintf(full, sizeof full, "refs/tags/%s", name);
	int result = git_reference_lookup(&tag, repository, full);
	if (result == GIT_ENOTFOUND || result == GIT_EINVALIDSPEC)
		return NULL;
	check(result);
	return tag;
}

static int delete_tags(arguments_t *arguments)
{
	int code = 0;
	for (int i = 0; i < arguments->count; i++) {
		git_reference *tag = find_tag(arguments->values[i]);
		if (!tag) {
			say(err, "error: tag '%s' not found.\n", arguments->values[i]);
			code = 1;
			continue;
		}
		const char *shown = short_id(git_reference_target(tag));
		check(git_reference_delete(tag));
		say(out, "Deleted tag '%s' (was %s)\n", arguments->values[i], shown);
	}
	return code;
}

int run_tag(arguments_t *arguments)
{
	static const char *signing[] = { "-s", "--sign", "-u", "--local-user", "-v", "--verify" };
	for (size_t i = 0; i < sizeof signing / sizeof *signing; i++) {
		if (take_flag(arguments, signing[i]))
			fail(129, "error: this git cannot sign tags or check signatures");
	}
	int is_annotated = take_flag(arguments, "-a") | take_flag(arguments, "--annotate"), force = take_flag(arguments, "-f") | take_flag(arguments, "--force");
	int is_delete = take_flag(arguments, "-d") | take_flag(arguments, "--delete"), is_list = take_flag(arguments, "-l") | take_flag(arguments, "--list");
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
	if (is_delete)
		return delete_tags(arguments);
	if (is_list || (!arguments->count && !message && !is_annotated))
		return list_tags(arguments);
	if (arguments->count < 1 || arguments->count > 2)
		fail(129, "usage: git tag [-a] [-f] [-m <message>] <name> [<commit>]\n   or: git tag -d <name>...\n   or: git tag [-l [<pattern>...]]");
	const char *name = arguments->values[0], *start = arguments->count > 1 ? arguments->values[1] : "HEAD";
	int is_valid;
	check(git_tag_name_is_valid(&is_valid, name));
	if (!is_valid)
		fail(128, "fatal: '%s' is not a valid tag name.", name);
	git_object *target;
	if (git_revparse_single(&target, repository, start) < 0)
		fail(128, "fatal: Failed to resolve '%s' as a valid ref.", start);
	git_reference *before = find_tag(name);
	if (before && !force)
		fail(128, "fatal: tag '%s' already exists", name);
	git_oid id;
	if (message || is_annotated) {
		if (!message)
			fail(128, "error: there is no editor for the message: use git tag -a -m \"...\"");
		git_buf clean = GIT_BUF_INIT;
		check(git_message_prettify(&clean, message, 1, '#'));
		check(git_tag_create(&id, repository, name, target, find_signature(), clean.ptr, force));
	} else
		check(git_tag_create_lightweight(&id, repository, name, target, force));
	if (before && !git_oid_equal(git_reference_target(before), &id))
		say(out, "Updated tag '%s' (was %s)\n", name, short_id(git_reference_target(before)));
	return 0;
}
