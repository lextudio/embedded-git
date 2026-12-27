// Makes the changes of a patch. libgit2 has this too, but refuses "\ No newline at end of file" before the end of a hunk, which a part of a file's
// changes can need, and new files with a space in the name.
#include "git.h"

typedef struct { char *text; size_t length; } buffer_t;

static void add(buffer_t *buffer, const char *text, size_t length)
{
	buffer->text = realloc(buffer->text, buffer->length + length + 1);
	memcpy(buffer->text + buffer->length, text, length);
	buffer->text[buffer->length += length] = 0;
}

typedef struct { size_t start; int is_at_start, is_at_end; buffer_t old, new; } hunk_t;
typedef struct { char *old_path, *new_path; unsigned new_mode; int is_new, is_deleted, count; hunk_t *hunks; buffer_t result; } file_t;

static const char *at, *text_end;
static int line_number;

static size_t line_length(void)
{
	const char *end = memchr(at, '\n', text_end - at);
	return (end ? end + 1 : text_end) - at;
}

static void next_line(void)
{
	at += line_length();
	line_number++;
}

static int starts_with(const char *start) { return (size_t)(text_end - at) >= strlen(start) && !strncmp(at, start, strlen(start)); }

_Noreturn static void fail_here(void) { fail(128, "error: corrupt patch at line %d", line_number); }

/** What follows "--- " or "+++ ", without "a/" or "b/", or NULL for no file. */
static char *read_path(size_t skipped)
{
	size_t length = line_length();
	char *path = calloc(length + 1, 1);
	memcpy(path, at + skipped, length - skipped);
	path[strcspn(path, *path == '"' ? "\r\n" : "\t\r\n")] = 0;
	if (*path == '"') {
		path[strcspn(path, "\t")] = 0;
		path = unquote(path);
	}
	if (!strcmp(path, "/dev/null"))
		return NULL;
	char *slash = strchr(path, '/');
	if (!slash || !slash[1])
		fail_here();
	return slash + 1;
}

/** "diff --git a/name b/name", for a file without lines. */
static char *read_header_path(void)
{
	size_t length = line_length() - 11;
	char *names = calloc(length + 1, 1);
	memcpy(names, at + 11, length);
	names[strcspn(names, "\r\n")] = 0;
	size_t half = strlen(names) / 2;
	if (names[half] != ' ' || strncmp(names, "a/", 2) || strncmp(names + half + 1, "b/", 2) || strncmp(names + 2, names + half + 3, half - 2))
		return NULL;
	return names + half + 3;
}

static void read_hunk(file_t *file)
{
	unsigned old_start, old_count = 1, new_start, new_count = 1;
	int read = 0;
	size_t length = line_length();
	char *header = calloc(length + 1, 1);
	memcpy(header, at, length);
	if (sscanf(header, "@@ -%u%n", &old_start, &read) != 1)
		fail_here();
	header += read;
	if (sscanf(header, ",%u%n", &old_count, &read) == 1)
		header += read;
	if (sscanf(header, " +%u%n", &new_start, &read) != 1)
		fail_here();
	header += read;
	if (sscanf(header, ",%u%n", &new_count, &read) == 1)
		header += read;
	if (strncmp(header, " @@", 3))
		fail_here();
	next_line();
	file->hunks = realloc(file->hunks, (file->count + 1) * sizeof *file->hunks);
	hunk_t *hunk = &file->hunks[file->count++];
	*hunk = (hunk_t){ .start = old_count && old_start ? old_start - 1 : old_start, .is_at_start = old_start <= 1, .is_at_end = 1 };
	add(&hunk->old, "", 0);
	add(&hunk->new, "", 0);
	char last = 0;
	while (at < text_end && (old_count || new_count || starts_with("\\ "))) {
		char kind = *at;
		length = line_length();
		if (starts_with("\\ ")) {
			if (!last)
				fail_here();
			if (last != '+' && hunk->old.length)
				hunk->old.length--;
			if (last != '-' && hunk->new.length)
				hunk->new.length--;
			next_line();
			last = 0;
			continue;
		}
		int is_empty = kind == '\n' || kind == '\r'; // Of a program that takes spaces away at the ends of lines.
		if ((!is_empty && kind != ' ' && kind != '-' && kind != '+') || at[length - 1] != '\n')
			fail_here();
		if (is_empty)
			kind = ' ';
		if ((kind != '+' && !old_count--) || (kind != '-' && !new_count--))
			fail_here();
		if (kind != '+')
			add(&hunk->old, at + !is_empty, length - !is_empty);
		if (kind != '-')
			add(&hunk->new, at + !is_empty, length - !is_empty);
		hunk->is_at_end = kind != ' '; // Lines after the changes are missing only at the end of a file.
		last = kind;
		next_line();
	}
	if (old_count || new_count)
		fail_here();
}

static file_t *read_patch(char *text, size_t length, int *count)
{
	file_t *files = NULL, *file = NULL;
	at = text;
	text_end = text + length;
	line_number = 1;
	*count = 0;
	for (; at < text_end; next_line()) {
		int is_header = starts_with("diff --git ");
		if (is_header || (starts_with("--- ") && (!file || file->count))) {
			files = realloc(files, (*count + 1) * sizeof *files);
			file = &files[(*count)++];
			*file = (file_t){ 0 };
			if (is_header) {
				file->old_path = file->new_path = read_header_path();
				continue;
			}
		}
		if (!file)
			continue; // Something is often said before a patch.
		if (starts_with("--- "))
			file->old_path = read_path(4);
		else if (starts_with("+++ "))
			file->new_path = read_path(4);
		else if (starts_with("new file mode ") || starts_with("new mode ")) {
			file->is_new |= starts_with("new file mode ");
			file->new_mode = strtoul(at + (starts_with("new mode ") ? 9 : 14), NULL, 8);
		} else if (starts_with("deleted file mode "))
			file->is_deleted = 1;
		else if (starts_with("rename ") || starts_with("copy ") || starts_with("GIT binary patch") || starts_with("Binary files "))
			fail(128, "error: this git applies no patches that rename files or change binary ones");
		else if (starts_with("@@ -")) {
			while (at < text_end && starts_with("@@ -"))
				read_hunk(file);
			if (at == text_end)
				break;
			at--; // The loop goes on to the next line.
			line_number--;
		}
	}
	for (int i = 0; i < *count; i++) {
		file = &files[i];
		file->is_new |= !file->old_path;
		file->is_deleted |= !file->new_path;
		if (file->is_new)
			file->old_path = NULL;
		if (file->is_deleted)
			file->new_path = NULL;
		const char *path = file->new_path ? file->new_path : file->old_path;
		if (!path || (!file->count && !file->is_new && !file->is_deleted && !file->new_mode))
			fail(128, "error: No valid patches in input");
		if (file->old_path && file->new_path && strcmp(file->old_path, file->new_path))
			fail(128, "error: this git applies no patches that rename files or change binary ones");
		if (file->new_mode && file->new_mode != GIT_FILEMODE_BLOB && file->new_mode != GIT_FILEMODE_BLOB_EXECUTABLE && file->new_mode != GIT_FILEMODE_LINK)
			fail(128, "error: invalid mode in the patch for %s", path);
		check_path(path);
	}
	return files;
}

/** Whether the old lines are there, as whole lines. */
static int fits(const hunk_t *hunk, buffer_t text, size_t place)
{
	size_t left = text.length - place;
	if (left < hunk->old.length || memcmp(text.text + place, hunk->old.text, hunk->old.length) || (hunk->is_at_start && place))
		return 0;
	int has_end = hunk->old.length && hunk->old.text[hunk->old.length - 1] != '\n';
	return left == hunk->old.length || (!hunk->is_at_end && !has_end);
}

/** The hunks go where they say, or to the nearest place with the same lines, as other changes can have moved them. */
static buffer_t change(const file_t *file, buffer_t text, const char *path)
{
	long moved = 0;
	for (int i = 0; i < file->count; i++) {
		const hunk_t *hunk = &file->hunks[i];
		size_t *starts = malloc((text.length + 2) * sizeof *starts), count = 0; // Of the lines, and of the end.
		starts[count++] = 0;
		for (size_t n = 0; n < text.length; n++) {
			if (text.text[n] == '\n' || n + 1 == text.length)
				starts[count++] = n + 1;
		}
		long wanted = (long)hunk->start + moved, last = (long)count - 1, place = -1;
		wanted = wanted < 0 ? 0 : wanted > last ? last : wanted;
		for (long distance = 0; distance <= last && place < 0; distance++) {
			if (wanted - distance >= 0 && fits(hunk, text, starts[wanted - distance]))
				place = wanted - distance;
			else if (wanted + distance <= last && fits(hunk, text, starts[wanted + distance]))
				place = wanted + distance;
		}
		if (place < 0)
			fail(1, "error: patch failed: %s:%zu\nerror: %s: patch does not apply", path, hunk->start + 1, path);
		buffer_t next = { 0 };
		add(&next, text.text ? text.text : "", starts[place]);
		add(&next, hunk->new.text, hunk->new.length);
		size_t rest = starts[place] + hunk->old.length;
		add(&next, text.text ? text.text + rest : "", text.length - rest);
		for (size_t n = 0; n < hunk->old.length; n++)
			moved -= hunk->old.text[n] == '\n';
		for (size_t n = 0; n < hunk->new.length; n++)
			moved += hunk->new.text[n] == '\n';
		moved += place - wanted;
		free(starts);
		free(text.text);
		text = next;
	}
	return text;
}

static buffer_t filter(const char *path, buffer_t text, git_filter_mode_t mode)
{
	git_filter_list *filters;
	check(git_filter_list_load(&filters, repository, NULL, path, mode, GIT_FILTER_ALLOW_UNSAFE));
	if (!filters)
		return text;
	git_buf changed = GIT_BUF_INIT;
	check(git_filter_list_apply_to_buffer(&changed, filters, text.text, text.length));
	buffer_t result = { 0 };
	add(&result, changed.ptr ? changed.ptr : "", changed.size);
	git_buf_dispose(&changed);
	return result;
}

int run_apply(arguments_t *arguments)
{
	int cached = take_flag(arguments, "--cached"), is_check = take_flag(arguments, "--check");
	char *spaces = take_value(arguments, "--whitespace");
	if (spaces && strcmp(spaces, "nowarn") && strcmp(spaces, "warn"))
		fail(129, "error: this git does not repair the spaces of a patch");
	end_options(arguments);
	if (arguments->count > 1)
		fail(129, "usage: git apply [--cached] [--check] [<patch>]");
	if (!git_repository_workdir(repository) && !cached)
		fail(128, "fatal: this operation must be run in a work tree");
	size_t length;
	int count;
	char *text = arguments->count && strcmp(arguments->values[0], "-") ? read_file(to_full_path(arguments->values[0]), &length) : read_input(&length);
	file_t *files = read_patch(text, length, &count);
	if (!count)
		fail(128, "error: No valid patches in input");
	git_index *index;
	check(git_repository_index(&index, repository));
	char **full = calloc(count, sizeof *full);
	for (int i = 0; i < count; i++) { // All of them have to fit before anything changes.
		file_t *file = &files[i];
		const char *path = file->new_path ? file->new_path : file->old_path;
		for (int n = 0; n < i; n++) {
			if (!strcmp(path, files[n].new_path ? files[n].new_path : files[n].old_path))
				fail(128, "error: this git applies no patch that has %s twice", path);
		}
		const git_index_entry *entry = git_index_get_bypath(index, path, 0);
		asprintf(&full[i], "%s%s", cached ? "" : git_repository_workdir(repository), path);
		unsigned mode = !cached ? file_mode(full[i]) : entry && !(entry->flags_extended & GIT_INDEX_ENTRY_INTENT_TO_ADD) ? entry->mode : 0;
		if (file->is_new && mode)
			fail(1, "error: %s: already exists in %s", path, cached ? "index" : "working directory");
		if (!file->is_new && !mode)
			fail(1, "error: %s: %s", path, cached ? "does not exist in index" : "No such file or directory");
		if (mode && mode != GIT_FILEMODE_BLOB && mode != GIT_FILEMODE_BLOB_EXECUTABLE && !(cached && mode == GIT_FILEMODE_LINK))
			fail(1, "error: %s: this git changes only usual files with a patch", path);
		if (file->is_new && !cached && file->new_mode == GIT_FILEMODE_LINK)
			fail(1, "error: %s: this git makes no links with a patch", path);
		buffer_t content = { 0 };
		add(&content, "", 0);
		if (mode && cached) {
			git_blob *blob;
			check(git_blob_lookup(&blob, repository, &entry->id));
			add(&content, git_blob_rawcontent(blob), git_blob_rawsize(blob));
			git_blob_free(blob);
		} else if (mode) {
			content.text = read_file(full[i], &content.length);
			content = filter(path, content, GIT_FILTER_TO_ODB);
		}
		if (!file->new_mode) // A patch of only lines does not say it.
			file->new_mode = mode ? mode : GIT_FILEMODE_BLOB;
		file->result = change(file, content, path);
		if (file->is_deleted && file->result.length)
			fail(1, "error: removal patch leaves file contents\nerror: %s: patch does not apply", path);
	}
	for (int i = 0; i < count && !is_check; i++) {
		file_t *file = &files[i];
		if (cached && file->is_deleted)
			check(git_index_remove(index, file->old_path, 0));
		else if (cached) {
			git_index_entry entry = { .path = file->new_path, .mode = file->new_mode };
			check(git_blob_create_from_buffer(&entry.id, repository, file->result.text, file->result.length));
			check(git_index_add(index, &entry));
		} else if (file->is_deleted) {
			if (delete_file(full[i]) < 0)
				fail(1, "error: unable to delete %s", file->old_path);
			delete_empty_folders(file->old_path);
		} else {
			buffer_t content = filter(file->new_path, file->result, GIT_FILTER_TO_WORKTREE);
			write_content(full[i], content.text, content.length, file->new_mode == GIT_FILEMODE_BLOB_EXECUTABLE);
		}
	}
	if (cached && !is_check)
		check(git_index_write(index));
	return 0;
}
