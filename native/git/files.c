// The few things that a command does itself with files, on each system. Paths have "/", also on Windows.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wincompatible-pointer-types" // libgit2's headers have some where size_t has 32 bits.
#include "git2_util.h"
#include "fs_path.h"
#include "futils.h"
#include "mwindow.h"
#include "path.h"
#include "repository.h"
#pragma clang diagnostic pop
#include "git.h"

int exists(const char *path)
{
	struct stat about; // A link counts, wherever it leads.
	return !p_lstat(path, &about);
}
int is_file(const char *path) { return git_fs_path_isfile(path); }
int delete_file(const char *path) { return p_unlink(path); }
void make_folder(const char *path) { p_mkdir(path, 0777); }

void delete_empty_folders(const char *path)
{
	const char *root = git_repository_workdir(repository);
	char *folder = strdup(path), *end;
	while ((end = strrchr(folder, '/'))) {
		*end = 0;
		git_str full = GIT_STR_INIT;
		check(git_str_joinpath(&full, root, folder));
		int result = p_rmdir(full.ptr);
		git_str_dispose(&full);
		if (result < 0)
			return;
	}
}

unsigned file_mode(const char *path)
{
	struct stat about;
	return p_lstat(path, &about) < 0 ? 0 : git_futils_canonical_mode(about.st_mode);
}

char *read_file(const char *path, size_t *length)
{
	if (file_mode(path) == GIT_FILEMODE_LINK) {
		char *text = malloc(8300);
		ssize_t size = p_readlink(path, text, 8299);
		if (size < 0)
			fail(128, "fatal: cannot read the link '%s'", path);
		text[*length = size] = 0;
		return text;
	}
	git_str content = GIT_STR_INIT;
	check(git_futils_readbuffer(&content, path));
	char *text = malloc(content.size + 1);
	memcpy(text, content.ptr, content.size);
	text[*length = content.size] = 0;
	git_str_dispose(&content);
	return text;
}

char *to_real_path(const char *path)
{
	git_str real = GIT_STR_INIT;
	if (git_fs_path_prettify(&real, path, NULL) < 0)
		return strdup(path);
	while (real.size > 1 && real.ptr[real.size - 1] == '/' && real.ptr[real.size - 2] != ':')
		real.ptr[--real.size] = 0;
	return strdup(real.ptr);
}

void write_file(const char *path, const char *text)
{
	git_str content = GIT_STR_INIT;
	check(git_str_sets(&content, text));
	check(git_futils_writebuffer(&content, path, O_CREAT | O_TRUNC | O_WRONLY, 0666));
	git_str_dispose(&content);
}

void write_content(const char *path, const char *text, size_t length, int is_program)
{
	git_str content = GIT_STR_INIT;
	check(git_str_set(&content, text, length));
	check(git_futils_mkpath2file(path, 0777));
	check(git_futils_writebuffer(&content, path, O_CREAT | O_TRUNC | O_WRONLY, is_program ? 0777 : 0666));
	git_str_dispose(&content);
	struct stat about;
	if (!p_stat(path, &about) && !(about.st_mode & 0100) != !is_program) // It was there with another mode.
		p_chmod(path, is_program ? (about.st_mode & 0777) | 0111 : about.st_mode & 0666);
}

char *unquote(const char *path)
{
	git_str text = GIT_STR_INIT;
	check(git_str_sets(&text, path));
	check(git_str_unquote(&text));
	char *result = strdup(text.ptr);
	git_str_dispose(&text);
	return result;
}

void check_path(const char *path)
{
	const char *root = git_repository_workdir(repository);
	if (!git_path_is_valid(repository, path, 0, GIT_PATH_REJECT_WORKDIR_DEFAULTS))
		fail(128, "error: invalid path '%s'", path);
	for (const char *slash = strchr(path, '/'); root && slash; slash = strchr(slash + 1, '/')) {
		char *folder;
		asprintf(&folder, "%s%.*s", root, (int)(slash - path), path);
		if (file_mode(folder) == GIT_FILEMODE_LINK)
			fail(1, "error: '%s' is beyond a symbolic link", path);
	}
}

// libgit2 keeps a list of the open packs, which stays in use if a command ends before it has given everything back.
extern git_mwindow_ctl git_mwindow__mem_ctl;

void close_packs(void)
{
	git_vector *packs = &git_mwindow__mem_ctl.windowfiles;
	for (size_t i = 0; i < packs->length; i++) {
		git_mwindow_file *pack = packs->contents[i];
		for (git_mwindow *window = pack->windows; window; window = window->next)
			git_futils_mmap_free(&window->window_map);
		p_close(pack->fd);
	}
	memset(&git_mwindow__mem_ctl, 0, sizeof git_mwindow__mem_ctl);
}
