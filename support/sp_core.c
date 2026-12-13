/* SPDX-License-Identifier: Apache-2.0 */
/* The collector, the pending error of each thread, SIGINT and threads. */

#include "sp_core.h"

#include <errno.h>
#include <locale.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>

#include <openssl/crypto.h>

#ifndef SP_NO_GC
#define GC_THREADS
#include <gc.h>
#endif

#include "sp_str.h"

/**
 * @brief The pending error of one thread; type is NULL when there is none.
 */

struct sp_err_state {
	const struct sp_exc_type *type;
	const char *msg;
	int err;
	struct sp_val *payload;
};

const struct sp_exc_type BaseException = { "BaseException", NULL };

SP_EXC_DEFINE(Exception, BaseException);
SP_EXC_DEFINE(KeyboardInterrupt, BaseException);
SP_EXC_DEFINE(SystemExit, BaseException);
SP_EXC_DEFINE(ArithmeticError, Exception);
SP_EXC_DEFINE(ZeroDivisionError, ArithmeticError);
SP_EXC_DEFINE(OverflowError, ArithmeticError);
SP_EXC_DEFINE(AssertionError, Exception);
SP_EXC_DEFINE(AttributeError, Exception);
SP_EXC_DEFINE(EOFError, Exception);
SP_EXC_DEFINE(ImportError, Exception);
SP_EXC_DEFINE(LookupError, Exception);
SP_EXC_DEFINE(IndexError, LookupError);
SP_EXC_DEFINE(KeyError, LookupError);
SP_EXC_DEFINE(MemoryError, Exception);
SP_EXC_DEFINE(NameError, Exception);
SP_EXC_DEFINE(OSError, Exception);
SP_EXC_DEFINE(FileNotFoundError, OSError);
SP_EXC_DEFINE(FileExistsError, OSError);
SP_EXC_DEFINE(PermissionError, OSError);
SP_EXC_DEFINE(IsADirectoryError, OSError);
SP_EXC_DEFINE(NotADirectoryError, OSError);
SP_EXC_DEFINE(InterruptedError, OSError);
SP_EXC_DEFINE(ProcessLookupError, OSError);
SP_EXC_DEFINE(ChildProcessError, OSError);
SP_EXC_DEFINE(BlockingIOError, OSError);
SP_EXC_DEFINE(TimeoutError, OSError);
SP_EXC_DEFINE(ConnectionError, OSError);
SP_EXC_DEFINE(BrokenPipeError, ConnectionError);
SP_EXC_DEFINE(ConnectionRefusedError, ConnectionError);
SP_EXC_DEFINE(ConnectionResetError, ConnectionError);
SP_EXC_DEFINE(ConnectionAbortedError, ConnectionError);
SP_EXC_DEFINE(RuntimeError, Exception);
SP_EXC_DEFINE(NotImplementedError, RuntimeError);
SP_EXC_DEFINE(RecursionError, RuntimeError);
SP_EXC_DEFINE(StopIteration, Exception);
SP_EXC_DEFINE(TypeError, Exception);
SP_EXC_DEFINE(ValueError, Exception);
SP_EXC_DEFINE(UnicodeError, ValueError);
SP_EXC_DEFINE(UnicodeDecodeError, UnicodeError);
SP_EXC_DEFINE(UnicodeEncodeError, UnicodeError);
SP_EXC_DEFINE(JSONDecodeError, ValueError);

static _Thread_local struct sp_err_state *tls_err;
static volatile sig_atomic_t sigint_flag;

#ifndef SP_NO_GC
/** The collector's own warning printer, which gc_warn() passes the rest to. */
static GC_warn_proc gc_default_warn;

/**
 * @brief Prints the collector's warnings, but its notice of large blocks.
 *
 * A program that builds a large table on purpose would otherwise see the
 * notice printed over its own output, on the terminal.
 *
 * @param msg  printf format of the warning, with one argument.
 * @param arg  Its argument.
 */

static void GC_CALLBACK gc_warn(char *msg, GC_word arg)
{
	if (strstr(msg, "very large block"))
		return;

	gc_default_warn(msg, arg);
}
#endif

void sp_init(void)
{
	static bool done;

	if (done)
		return;

	done = true;

	/*
	 * Background threads may still hash while the program exits: OpenSSL
	 * must not free its global state from an exit handler under them.
	 */

	OPENSSL_init_crypto(OPENSSL_INIT_NO_ATEXIT, NULL);

#ifndef SP_NO_GC
	GC_set_handle_fork(1);
	GC_INIT();
	GC_allow_register_threads();
	gc_default_warn = GC_get_warn_proc();
	GC_set_warn_proc(gc_warn);
#endif

	if (!setlocale(LC_CTYPE, "C.UTF-8"))
		setlocale(LC_CTYPE, "en_US.UTF-8");

	/* A closed pipe is reported by write() as EPIPE instead of ending the process. */

	signal(SIGPIPE, SIG_IGN);
}

void *sp_alloc(size_t size)
{
	void *ptr;

#ifndef SP_NO_GC
	ptr = GC_MALLOC(size ? size : 1);
#else
	ptr = calloc(1, size ? size : 1);
#endif

	if (!ptr)
		sp_panic("out of memory (%zu bytes)", size);

	return ptr;
}

void *sp_alloc_atomic(size_t size)
{
	void *ptr;

#ifndef SP_NO_GC
	ptr = GC_MALLOC_ATOMIC(size ? size : 1);
#else
	ptr = malloc(size ? size : 1);
#endif

	if (!ptr)
		sp_panic("out of memory (%zu bytes)", size);

	memset(ptr, 0, size ? size : 1);

	return ptr;
}

void *sp_realloc(void *ptr, size_t size)
{
#ifndef SP_NO_GC
	ptr = GC_REALLOC(ptr, size ? size : 1);
#else
	ptr = realloc(ptr, size ? size : 1);
#endif

	if (!ptr)
		sp_panic("out of memory (%zu bytes)", size);

	return ptr;
}

#ifndef SP_NO_GC
/**
 * @brief What sp_set_finalizer() registered for one object.
 */

struct finalizer {
	void (*fn)(void *obj, void *ctx);
	void *ctx;
};

/**
 * @brief Passes the collector's notification on to the registered function.
 *
 * @param obj   Object being collected.
 * @param data  Its struct finalizer.
 */

static void run_finalizer(void *obj, void *data)
{
	struct finalizer *fin = data;

	fin->fn(obj, fin->ctx);
}
#endif

void sp_set_finalizer(void *obj, void (*fn)(void *obj, void *ctx), void *ctx)
{
#ifndef SP_NO_GC
	struct finalizer *fin = GC_MALLOC_UNCOLLECTABLE(sizeof(*fin));

	fin->fn = fn;
	fin->ctx = ctx;
	GC_REGISTER_FINALIZER_NO_ORDER(obj, run_finalizer, fin, NULL, NULL);
#else
	(void)obj;
	(void)fn;
	(void)ctx;
#endif
}

void sp_panic(const char *fmt, ...)
{
	va_list ap;

	fputs("spear: fatal: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	abort();
}

/**
 * @brief Gives the calling thread's error state, creating it on first use.
 *
 * The collector does not scan thread-local storage, so the state lives in an
 * uncollectable block, which it does scan.
 *
 * @return The state.
 */

static struct sp_err_state *err_state(void)
{
	if (!tls_err) {
#ifndef SP_NO_GC
		tls_err = GC_MALLOC_UNCOLLECTABLE(sizeof(*tls_err));
#else
		tls_err = malloc(sizeof(*tls_err));
#endif
		memset(tls_err, 0, sizeof(*tls_err));
	}

	return tls_err;
}

/**
 * @brief Makes an error pending for the calling thread, in place of any other.
 *
 * @param type     Exception type.
 * @param payload  The exception's attributes; may be NULL.
 * @param err      errno value; 0 when the error does not come from one.
 * @param msg      Message.
 */

static void set_error(const struct sp_exc_type *type, struct sp_val *payload,
		      int err, const char *msg)
{
	struct sp_err_state *state = err_state();

	state->type = type;
	state->msg = msg;
	state->err = err;
	state->payload = payload;
}

void *sp_raise(const struct sp_exc_type *type, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	set_error(type, NULL, 0, sp_vfmt(fmt, ap));
	va_end(ap);

	return NULL;
}

void *sp_raise_with(const struct sp_exc_type *type, struct sp_val *payload,
		    const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	set_error(type, payload, 0, sp_vfmt(fmt, ap));
	va_end(ap);

	return NULL;
}

/**
 * @brief Picks the OSError subtype that matches an errno value.
 *
 * @param err  errno value.
 * @return The subtype; OSError itself when none is more specific.
 */

static const struct sp_exc_type *errno_type(int err)
{
	switch (err) {
	case ENOENT:
		return &FileNotFoundError;
	case EEXIST:
		return &FileExistsError;
	case EACCES:
	case EPERM:
		return &PermissionError;
	case EISDIR:
		return &IsADirectoryError;
	case ENOTDIR:
		return &NotADirectoryError;
	case EINTR:
		return &InterruptedError;
	case ESRCH:
		return &ProcessLookupError;
	case ECHILD:
		return &ChildProcessError;
	case EAGAIN:
	case EALREADY:
	case EINPROGRESS:
		return &BlockingIOError;
	case ETIMEDOUT:
		return &TimeoutError;
	case EPIPE:
	case ESHUTDOWN:
		return &BrokenPipeError;
	case ECONNREFUSED:
		return &ConnectionRefusedError;
	case ECONNRESET:
		return &ConnectionResetError;
	case ECONNABORTED:
		return &ConnectionAbortedError;
	default:
		return &OSError;
	}
}

void *sp_raise_errno(int err, const char *path)
{
	const char *msg;

	if (path)
		msg = sp_fmt("[Errno %d] %s: %s", err, strerror(err), sp_repr(path));
	else
		msg = sp_fmt("[Errno %d] %s", err, strerror(err));

	set_error(errno_type(err), NULL, err, msg);

	return NULL;
}

bool sp_err(void)
{
	return tls_err && tls_err->type;
}

bool sp_exc_issubclass(const struct sp_exc_type *type, const struct sp_exc_type *base)
{
	for (; type; type = type->base)
		if (type == base)
			return true;

	return false;
}

bool sp_err_is(const struct sp_exc_type *type)
{
	return sp_err() && sp_exc_issubclass(tls_err->type, type);
}

const struct sp_exc_type *sp_err_type(void)
{
	return sp_err() ? tls_err->type : NULL;
}

const char *sp_err_msg(void)
{
	return sp_err() ? tls_err->msg : "";
}

int sp_err_errno(void)
{
	return sp_err() ? tls_err->err : 0;
}

struct sp_val *sp_err_payload(void)
{
	return sp_err() ? tls_err->payload : NULL;
}

void sp_err_clear(void)
{
	if (tls_err)
		memset(tls_err, 0, sizeof(*tls_err));
}

const char *sp_err_format(void)
{
	if (!sp_err())
		return "";

	if (!tls_err->msg[0])
		return tls_err->type->name;

	return sp_fmt("%s: %s", tls_err->type->name, tls_err->msg);
}

const char *sp_err_repr(void)
{
	if (!sp_err())
		return "";

	if (!tls_err->msg[0])
		return sp_fmt("%s()", tls_err->type->name);

	return sp_fmt("%s(%s)", tls_err->type->name, sp_repr(tls_err->msg));
}

struct sp_err_state *sp_err_fetch(void)
{
	struct sp_err_state *saved;

	if (!sp_err())
		return NULL;

	saved = SP_NEW(struct sp_err_state);
	*saved = *tls_err;
	sp_err_clear();

	return saved;
}

void sp_err_restore(struct sp_err_state *state)
{
	if (state)
		*err_state() = *state;
}

/**
 * @brief SIGINT handler: sets the flag and nothing else.
 *
 * @param sig  Unused.
 */

static void on_sigint(int sig)
{
	(void)sig;
	sigint_flag = 1;
}

void sp_sigint_install(void)
{
	struct sigaction sa;

	/* No SA_RESTART: a blocked read() must return so the flag is seen. */

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sigint;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
}

bool sp_sigint_pending(void)
{
	return sigint_flag != 0;
}

void sp_sigint_clear(void)
{
	sigint_flag = 0;
}

int sp_check_interrupt(void)
{
	if (!sigint_flag)
		return 0;

	sigint_flag = 0;
	sp_raise(&KeyboardInterrupt, "%s", "");

	return -1;
}

int sp_thread_create(unsigned long *thread, void *(*fn)(void *), void *arg)
{
	pthread_t tid;
	int rc = pthread_create(&tid, NULL, fn, arg);

	if (rc == 0 && thread)
		*thread = (unsigned long)tid;

	return rc;
}

int sp_thread_join(unsigned long thread, void **result)
{
	return pthread_join((pthread_t)thread, result);
}

int sp_thread_detach(unsigned long thread)
{
	return pthread_detach((pthread_t)thread);
}
