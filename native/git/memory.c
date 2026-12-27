// The memory of one command. A command can end anywhere (see fail), so nobody frees all of it one by one: free_all does.
#include "git.h"
#include <git2/sys/alloc.h>
#undef malloc
#undef realloc
#undef free

typedef struct block {
	_Alignas(16) struct block *before;
	struct block *after;
} block_t;
static block_t *last;

static void *link_block(block_t *block)
{
	if (!block)
		return NULL;
	block->before = last;
	block->after = NULL;
	if (last)
		last->after = block;
	last = block;
	return block + 1;
}

static block_t *unlink_block(void *memory)
{
	block_t *block = (block_t *)memory - 1;
	if (block->before)
		block->before->after = block->after;
	if (block->after)
		block->after->before = block->before;
	else
		last = block->before;
	return block;
}

void *command_malloc(size_t size) { return size > SIZE_MAX - sizeof(block_t) ? NULL : link_block(malloc(sizeof(block_t) + size)); }

void *command_realloc(void *memory, size_t size)
{
	if (!memory)
		return command_malloc(size);
	if (size > SIZE_MAX - sizeof(block_t))
		return NULL;
	block_t *block = unlink_block(memory), *moved = realloc(block, sizeof(block_t) + size);
	if (moved)
		return link_block(moved);
	link_block(block);
	return NULL;
}

void command_free(void *memory)
{
	if (memory)
		free(unlink_block(memory));
}

void *command_calloc(size_t count, size_t size)
{
	void *memory = size && count > SIZE_MAX / size ? NULL : command_malloc(count * size);
	return memory ? memset(memory, 0, count * size) : NULL;
}

char *command_strdup(const char *text)
{
	size_t size = strlen(text) + 1;
	char *copy = command_malloc(size);
	return copy ? memcpy(copy, text, size) : NULL;
}

int command_asprintf(char **text, const char *format, ...)
{
	va_list values, again;
	va_start(values, format);
	va_copy(again, values);
	int length = vsnprintf(NULL, 0, format, values);
	*text = length < 0 ? NULL : command_malloc((size_t)length + 1);
	if (*text)
		vsnprintf(*text, (size_t)length + 1, format, again);
	va_end(again);
	va_end(values);
	return *text ? length : -1;
}

static void *libgit2_malloc(size_t size, const char *file, int line) { return command_malloc(size); }
static void *libgit2_realloc(void *memory, size_t size, const char *file, int line) { return command_realloc(memory, size); }

int use_command_memory(void)
{
	git_allocator allocator = { libgit2_malloc, libgit2_realloc, command_free };
	return git_libgit2_opts(GIT_OPT_SET_ALLOCATOR, &allocator);
}

void free_all(void)
{
	while (last)
		command_free(last + 1);
}
