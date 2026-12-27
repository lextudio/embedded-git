// Git's requests over HTTPS, which the host makes. This thread waits for each.
#include "git.h"
#include <git2/sys/errors.h>
#include <git2/sys/transport.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	git_smart_subtransport parent;
	char repository[2000];
} connection_t;

typedef struct {
	git_smart_subtransport_stream parent;
	char path[2100];
	int is_post, is_open;
	char *body;
	size_t length, capacity;
} exchange_t;

static int exchange_read(git_smart_subtransport_stream *stream, char *buffer, size_t size, size_t *read)
{
	exchange_t *exchange = (exchange_t *)stream;
	if (!exchange->is_open) {
		int status = host_open(exchange->is_post ? "POST" : "GET", exchange->path, exchange->body, exchange->length);
		if (status != 200) {
			char reason[500];
			host_reason(reason, sizeof reason);
			git_error_set_str(GIT_ERROR_HTTP, reason);
			return status == 401 ? GIT_EAUTH : GIT_ERROR;
		}
		exchange->is_open = 1;
	}
	int count = host_read(buffer, size);
	if (count < 0) {
		git_error_set_str(GIT_ERROR_NET, "the connection broke off");
		return GIT_ERROR;
	}
	*read = count;
	return 0;
}

static int exchange_write(git_smart_subtransport_stream *stream, const char *buffer, size_t length)
{
	exchange_t *exchange = (exchange_t *)stream;
	if (exchange->length + length > exchange->capacity) {
		size_t capacity = (exchange->length + length) * 2;
		char *body = realloc(exchange->body, capacity);
		if (!body) {
			git_error_set_oom();
			return GIT_ERROR;
		}
		exchange->body = body;
		exchange->capacity = capacity;
	}
	memcpy(exchange->body + exchange->length, buffer, length);
	exchange->length += length;
	return 0;
}

static void exchange_free(git_smart_subtransport_stream *stream)
{
	free(((exchange_t *)stream)->body);
	free(stream);
}

/** "https://host/path" of any form of an address, without ".git", or false. */
static int find_repository(char *into, size_t size, const char *url)
{
	static const char *schemes[] = { "https://", "http://", "git://", "ssh://" };
	const char *rest = NULL;
	for (size_t i = 0; i < sizeof schemes / sizeof *schemes && !rest; i++) {
		if (!strncasecmp(url, schemes[i], strlen(schemes[i])))
			rest = url + strlen(schemes[i]);
	}
	int is_short = !rest; // git@host:path
	if (is_short)
		rest = url;
	const char *name = strpbrk(rest, "@/");
	if (name && *name == '@')
		rest = name + 1; // Whoever the host signs in.
	size_t host = strcspn(rest, ":/");
	int is_plain = !strncasecmp(url, "http://", 7) && host == 9 && (!strncmp(rest, "127.0.0.1", 9) || !strncasecmp(rest, "localhost", 9));
	if (snprintf(into, size, "%s%s", is_plain ? "http://" : "https://", rest) >= (int)size)
		return 0;
	char *colon = strchr(into + 8, ':');
	if (is_short && colon)
		*colon = '/';
	size_t length = strlen(into);
	while (length && into[length - 1] == '/')
		into[--length] = 0;
	if (length > 4 && !strcmp(into + length - 4, ".git"))
		into[length - 4] = 0;
	return 1;
}

static int connection_action
(git_smart_subtransport_stream **out, git_smart_subtransport *transport, const char *url, git_smart_service_t action)
{
	static const char *requests[] = {
		[GIT_SERVICE_UPLOADPACK_LS] = "info/refs?service=git-upload-pack", [GIT_SERVICE_UPLOADPACK] = "git-upload-pack",
		[GIT_SERVICE_RECEIVEPACK_LS] = "info/refs?service=git-receive-pack", [GIT_SERVICE_RECEIVEPACK] = "git-receive-pack",
	};
	connection_t *connection = (connection_t *)transport;
	if (url && !find_repository(connection->repository, sizeof connection->repository, url)) {
		git_error_set_str(GIT_ERROR_NET, "the address of the repository is too long");
		return GIT_ERROR;
	}
	exchange_t *exchange = calloc(1, sizeof *exchange);
	exchange->parent = (git_smart_subtransport_stream){ transport, exchange_read, exchange_write, exchange_free };
	exchange->is_post = action == GIT_SERVICE_UPLOADPACK || action == GIT_SERVICE_RECEIVEPACK;
	snprintf(exchange->path, sizeof exchange->path, "%s.git/%s", connection->repository, requests[action]);
	*out = &exchange->parent;
	return 0;
}

static int connection_close(git_smart_subtransport *transport) { return 0; }
static void connection_free(git_smart_subtransport *transport) { free(transport); }

static int connection_new(git_smart_subtransport **out, git_transport *owner, void *parameter)
{
	connection_t *connection = calloc(1, sizeof *connection);
	connection->parent = (git_smart_subtransport){ connection_action, connection_close, connection_free };
	*out = &connection->parent;
	return 0;
}

// A submodule often has an address for SSH. libgit2 takes "git@github.com:..." for "ssh://".
static const char *schemes[] = { "https", "http", "git", "ssh" };
int register_network(void)
{
	static git_smart_subtransport_definition definition = { connection_new, 1, NULL };
	for (size_t i = 0; i < sizeof schemes / sizeof *schemes; i++) {
		int error = git_transport_register(schemes[i], git_transport_smart, &definition);
		if (error < 0)
			return error;
	}
	return 0;
}

/** libgit2 keeps them beyond its end. */
void unregister_network(void)
{
	for (size_t i = 0; i < sizeof schemes / sizeof *schemes; i++)
		git_transport_unregister(schemes[i]);
}
