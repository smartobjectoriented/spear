/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The collector, the pending error of each thread, SIGINT and threads. */

#include <common/sp_core.h>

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

#include <common/sp_str.h>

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

static thread_local struct sp_err_state *tls_err;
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

/**
 * @brief Starts the collector, selects a UTF-8 locale and ignores SIGPIPE.
 *
 * Must be the first call of every main(). Later calls do nothing.
 */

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

/**
 * @brief Allocates zeroed, collected memory that may hold pointers.
 *
 * @param size  Number of bytes.
 * @return The block. Never NULL: running out of memory is fatal.
 */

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

/**
 * @brief Allocates an object in the collected heap.
 *
 * @param size  Size of the object.
 * @return Zeroed memory; never NULL.
 */

void *Object::operator new(size_t size)
{
	return sp_alloc(size);
}

/**
 * @brief Allocates zeroed, collected memory that the collector does not scan.
 *
 * The block must not hold pointers to collected memory: use it for text and
 * numbers.
 *
 * @param size  Number of bytes.
 * @return The block. Never NULL: running out of memory is fatal.
 */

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

/**
 * @brief Resizes a block obtained from sp_alloc() or sp_alloc_atomic().
 *
 * @param ptr   Block to resize; NULL allocates a new one.
 * @param size  New number of bytes.
 * @return The block, which may have moved. Never NULL.
 */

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
	struct finalizer *fin = static_cast<finalizer*>(data);

	fin->fn(obj, fin->ctx);
}
#endif

/**
 * @brief Registers a function to run when an object is collected.
 *
 * Releases an external resource the object owns. Does nothing when the
 * library is built without the collector.
 *
 * @param obj  Collected object to watch.
 * @param fn   Called as fn(obj, ctx) once obj is unreachable.
 * @param ctx  Passed to fn.
 */

void sp_set_finalizer(void *obj, void (*fn)(void *obj, void *ctx), void *ctx)
{
#ifndef SP_NO_GC
	struct finalizer *fin = static_cast<finalizer*>(GC_MALLOC_UNCOLLECTABLE(sizeof(*fin)));

	fin->fn = fn;
	fin->ctx = ctx;
	GC_REGISTER_FINALIZER_NO_ORDER(obj, run_finalizer, fin, NULL, NULL);
#else
	(void)obj;
	(void)fn;
	(void)ctx;
#endif
}

/**
 * @brief Prints a fatal message on stderr and aborts.
 *
 * @param fmt  printf format of the message.
 * @param ...  Arguments of the format.
 */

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
		tls_err = static_cast<sp_err_state*>(GC_MALLOC_UNCOLLECTABLE(sizeof(*tls_err)));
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

/**
 * @brief Records a pending error for the calling thread.
 *
 * @param type  Exception type.
 * @param fmt   printf format of the message: the text the exception prints as.
 * @param ...   Arguments of the format.
 * @return Always NULL, so that a function can end with `return sp_raise(...)`.
 */

void *sp_raise(const struct sp_exc_type *type, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	set_error(type, NULL, 0, sp_vfmt(fmt, ap));
	va_end(ap);

	return NULL;
}

/**
 * @brief Records a pending error that carries the exception's attributes.
 *
 * @param type     Exception type.
 * @param payload  The attributes, usually a dict; read back with sp_err_payload().
 * @param fmt      printf format of the message.
 * @param ...      Arguments of the format.
 * @return Always NULL.
 */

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

/**
 * @brief Records the OSError subtype that matches an errno value.
 *
 * The message is "[Errno N] description", followed by ": 'path'" when a path
 * is given.
 *
 * @param err   errno value.
 * @param path  File the error is about; may be NULL.
 * @return Always NULL.
 */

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

/**
 * @brief Tells whether the calling thread has a pending error.
 *
 * @return true when an error is pending.
 */

bool sp_err(void)
{
	return tls_err && tls_err->type;
}

/**
 * @brief Tells whether an exception type derives from another.
 *
 * @param type  Type to test.
 * @param base  Candidate ancestor.
 * @return true when type is base or one of its subtypes.
 */

bool sp_exc_issubclass(const struct sp_exc_type *type, const struct sp_exc_type *base)
{
	for (; type; type = type->base)
		if (type == base)
			return true;

	return false;
}

/**
 * @brief Tells whether the pending error is of a type or of one of its subtypes.
 *
 * @param type  Exception type to test against.
 * @return false when it is not, and when no error is pending.
 */

bool sp_err_is(const struct sp_exc_type *type)
{
	return sp_err() && sp_exc_issubclass(tls_err->type, type);
}

/**
 * @brief Gives the type of the pending error.
 *
 * @return The type; NULL when no error is pending.
 */

const struct sp_exc_type *sp_err_type(void)
{
	return sp_err() ? tls_err->type : NULL;
}

/**
 * @brief Gives the message of the pending error.
 *
 * @return The message; "" when no error is pending.
 */

const char *sp_err_msg(void)
{
	return sp_err() ? tls_err->msg : "";
}

/**
 * @brief Gives the errno value of the pending error.
 *
 * @return The value sp_raise_errno() recorded; 0 for any other error or none.
 */

int sp_err_errno(void)
{
	return sp_err() ? tls_err->err : 0;
}

/**
 * @brief Gives the attributes of the pending error.
 *
 * @return The payload sp_raise_with() recorded; NULL for any other error or none.
 */

struct sp_val *sp_err_payload(void)
{
	return sp_err() ? tls_err->payload : NULL;
}

/**
 * @brief Clears the pending error: the caller has handled it.
 */

void sp_err_clear(void)
{
	if (tls_err)
		memset(tls_err, 0, sizeof(*tls_err));
}

/**
 * @brief Formats the pending error as "ValueError: message".
 *
 * @return The text; the type name alone when the message is empty, "" when no
 *         error is pending.
 */

const char *sp_err_format(void)
{
	if (!sp_err())
		return "";

	if (!tls_err->msg[0])
		return tls_err->type->name;

	return sp_fmt("%s: %s", tls_err->type->name, tls_err->msg);
}

/**
 * @brief Formats the pending error as "ValueError('message')".
 *
 * @return The text; "ValueError()" when the message is empty, "" when no
 *         error is pending.
 */

const char *sp_err_repr(void)
{
	if (!sp_err())
		return "";

	if (!tls_err->msg[0])
		return sp_fmt("%s()", tls_err->type->name);

	return sp_fmt("%s(%s)", tls_err->type->name, sp_repr(tls_err->msg));
}

/**
 * @brief Sets the pending error aside and clears it.
 *
 * For cleanup that must run whether or not an error is pending: fetch, run
 * the cleanup, then sp_err_restore().
 *
 * @return The saved error; NULL when none was pending.
 */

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

/**
 * @brief Makes an error saved by sp_err_fetch() pending again.
 *
 * @param state  The saved error; NULL leaves the pending state as it is.
 */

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

/**
 * @brief Makes SIGINT set a flag instead of ending the process.
 *
 * Blocking sp_ calls and long loops then call sp_check_interrupt() to turn
 * the flag into a pending error.
 */

void sp_sigint_install(void)
{
	struct sigaction sa;

	/* No SA_RESTART: a blocked read() must return so the flag is seen. */

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sigint;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
}

/**
 * @brief Tells whether a SIGINT is waiting to be handled.
 *
 * @return true when the flag is set.
 */

bool sp_sigint_pending(void)
{
	return sigint_flag != 0;
}

/**
 * @brief Forgets a SIGINT that has not been handled.
 */

void sp_sigint_clear(void)
{
	sigint_flag = 0;
}

/**
 * @brief Turns a received SIGINT into a pending error and resets the flag.
 *
 * @return 0 when no SIGINT was received; -1 with a pending error otherwise.
 * @exception KeyboardInterrupt when the flag was set.
 */

int sp_check_interrupt(void)
{
	if (!sigint_flag)
		return 0;

	sigint_flag = 0;
	sp_raise(&KeyboardInterrupt, "%s", "");

	return -1;
}

/**
 * @brief Starts a thread.
 *
 * Threads must be created here so that the collector knows their stacks.
 * Mutexes and condition variables are plain pthreads.
 *
 * @param thread  Receives the thread's identifier; may be NULL.
 * @param fn      Function the thread runs.
 * @param arg     Passed to fn.
 * @return 0, or an errno value; no pending error is recorded.
 */

int sp_thread_create(unsigned long *thread, void *(*fn)(void *), void *arg)
{
	pthread_t tid;
	int rc = pthread_create(&tid, NULL, fn, arg);

	if (rc == 0 && thread)
		*thread = (unsigned long)tid;

	return rc;
}

/**
 * @brief Waits for a thread to end.
 *
 * @param thread  Identifier from sp_thread_create().
 * @param result  Receives the value fn returned; may be NULL.
 * @return 0, or an errno value; no pending error is recorded.
 */

int sp_thread_join(unsigned long thread, void **result)
{
	return pthread_join((pthread_t)thread, result);
}

/**
 * @brief Lets a thread release its resources by itself when it ends.
 *
 * @param thread  Identifier from sp_thread_create().
 * @return 0, or an errno value; no pending error is recorded.
 */

int sp_thread_detach(unsigned long thread)
{
	return pthread_detach((pthread_t)thread);
}
