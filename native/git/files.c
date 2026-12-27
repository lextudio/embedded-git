// The few things that a command does itself with files, on each system. Paths have "/", also on Windows.
#include "git2_util.h"
#include "fs_path.h"
#include "futils.h"
#include "git.h"

int exists(const char *path) { return git_fs_path_exists(path); }
int is_file(const char *path) { return git_fs_path_isfile(path); }
void delete_file(const char *path) { p_unlink(path); }
void make_folder(const char *path) { p_mkdir(path, 0777); }

void write_file(const char *path, const char *text)
{
	git_str content = GIT_STR_INIT;
	check(git_str_sets(&content, text));
	check(git_futils_writebuffer(&content, path, O_CREAT | O_TRUNC | O_WRONLY, 0666));
	git_str_dispose(&content);
}
