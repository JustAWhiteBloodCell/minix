/*
 * Checks of the GLib port: the parts that the LXQt desktop and D-Bus use.
 * A main loop with a timeout and an idle source, a pipe source (poll),
 * a thread pool, a GObject signal, GRegex (pcre2), file I/O with GIO,
 * g_spawn_command_line_sync, and GSubprocess with a pipe.
 * Each failed check writes a FAIL: line; the exit status is the number of
 * failures.
 */
#include <gio/gio.h>
#include <glib-unix.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
check(int ok, const char *what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

static gboolean
on_timeout(gpointer data)
{
	*(int *)data += 1;
	return G_SOURCE_REMOVE;
}

static gboolean
on_idle(gpointer data)
{
	*(int *)data += 10;
	return G_SOURCE_REMOVE;
}

static gboolean
on_quit(gpointer loop)
{
	g_main_loop_quit(loop);
	return G_SOURCE_REMOVE;
}

static gboolean
on_pipe(gint fd, GIOCondition cond, gpointer data)
{
	char c;

	if (read(fd, &c, 1) == 1 && c == 'x')
		*(int *)data = 1;
	return G_SOURCE_REMOVE;
}

static void
work(gpointer item, gpointer data)
{
	g_atomic_int_add((gint *)data, GPOINTER_TO_INT(item));
}

static void
on_notify(GObject *obj, GParamSpec *spec, gpointer data)
{
	*(int *)data += 1;
}

int
main(void)
{
	GMainLoop *loop = g_main_loop_new(NULL, FALSE);
	GError *error = NULL;
	int fired = 0, piped = 0, fds[2], notified = 0;
	gint sum = 0;

	alarm(60);

	/* The main loop: a timeout, an idle source and a pipe (poll). */
	g_timeout_add(50, on_timeout, &fired);
	g_idle_add(on_idle, &fired);
	if (pipe(fds) == 0) {
		g_unix_fd_add(fds[0], G_IO_IN, on_pipe, &piped);
		(void)write(fds[1], "x", 1);
	}
	g_timeout_add(300, on_quit, loop);
	g_main_loop_run(loop);
	check(fired == 11, "the main loop runs a timeout and an idle source");
	check(piped == 1, "the main loop sees data on a pipe");

	/* A thread pool of four threads adds 1 to 1000. */
	GThreadPool *pool = g_thread_pool_new(work, &sum, 4, FALSE, &error);
	for (int i = 1; i <= 1000; i++)
		g_thread_pool_push(pool, GINT_TO_POINTER(i), NULL);
	g_thread_pool_free(pool, FALSE, TRUE);
	check(sum == 500500, "a thread pool of four threads does all the work");

	/* A GObject property change emits notify. */
	GObject *obj = g_object_new(G_TYPE_SIMPLE_ACTION, "name", "a", NULL);
	g_signal_connect(obj, "notify::enabled", G_CALLBACK(on_notify), &notified);
	g_object_set(obj, "enabled", FALSE, NULL);
	check(notified == 1, "a GObject property change emits notify");
	g_object_unref(obj);

	/* GRegex uses pcre2. */
	GRegex *re = g_regex_new("^(\\w+)-(\\d+)$", 0, 0, &error);
	GMatchInfo *match = NULL;
	gboolean ok = re && g_regex_match(re, "minix-3", 0, &match);
	char *num = ok ? g_match_info_fetch(match, 2) : NULL;
	check(num && strcmp(num, "3") == 0, "GRegex (pcre2) finds a group");
	g_free(num);
	if (match)
		g_match_info_free(match);
	if (re)
		g_regex_unref(re);

	/* GIO writes and reads a file. */
	GFile *file = g_file_new_for_path("/tmp/glibcheck.txt");
	char *contents = NULL;
	gsize len = 0;
	ok = g_file_replace_contents(file, "hello", 5, NULL, FALSE,
	    G_FILE_CREATE_NONE, NULL, NULL, &error) &&
	    g_file_load_contents(file, NULL, &contents, &len, NULL, &error);
	check(ok && len == 5 && memcmp(contents, "hello", 5) == 0,
	    "GIO writes and reads a file");
	g_free(contents);
	g_file_delete(file, NULL, NULL);
	g_object_unref(file);
	g_clear_error(&error);

	/* A child process. */
	char *out = NULL;
	int status = -1;
	ok = g_spawn_command_line_sync("echo spawned", &out, NULL, &status, &error);
	check(ok && status == 0 && out && strcmp(out, "spawned\n") == 0,
	    "g_spawn_command_line_sync runs a command and reads its output");
	g_free(out);
	g_clear_error(&error);

	GSubprocess *proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
	    G_SUBPROCESS_FLAGS_STDOUT_PIPE, &error, "tr", "a-z", "A-Z", NULL);
	char *upper = NULL;
	ok = proc && g_subprocess_communicate_utf8(proc, "minix", NULL, &upper,
	    NULL, &error);
	check(ok && upper && strcmp(upper, "MINIX") == 0,
	    "GSubprocess writes to a child and reads its output");
	g_free(upper);
	if (error)
		printf("error: %s\n", error->message);
	g_clear_error(&error);

	g_main_loop_unref(loop);
	printf("%d failures\n", failures);
	return failures;
}
