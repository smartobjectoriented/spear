/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Allocation, pending-error state, threads and interrupts.
 *
 * Memory is garbage collected: nothing obtained from sp_alloc() or from any
 * other sp_ function is ever freed by the caller. Memory handed out by an
 * external library (malloc, sqlite, curl, pcre2) keeps that library's rules.
 */

#ifndef SP_CORE_H
#define SP_CORE_H

#include <initializer_list>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

class Object;

/**
 * @brief Number of elements of an array (not of a pointer).
 */

#define SP_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/**
 * @brief Marks a function as printf-like so that the compiler checks its arguments.
 */

#define SP_PRINTF(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))

/**
 * @brief Starts the collector, selects a UTF-8 locale and ignores SIGPIPE.
 *
 * Must be the first call of every main(). Later calls do nothing.
 */

void sp_init(void);

/**
 * @brief Allocates zeroed, collected memory that may hold pointers.
 *
 * @param size  Number of bytes.
 * @return The block. Never NULL: running out of memory is fatal.
 */

void *sp_alloc(size_t size);

/**
 * @brief Allocates zeroed, collected memory that the collector does not scan.
 *
 * The block must not hold pointers to collected memory: use it for text and
 * numbers.
 *
 * @param size  Number of bytes.
 * @return The block. Never NULL: running out of memory is fatal.
 */

void *sp_alloc_atomic(size_t size);

/**
 * @brief Resizes a block obtained from sp_alloc() or sp_alloc_atomic().
 *
 * @param ptr   Block to resize; NULL allocates a new one.
 * @param size  New number of bytes.
 * @return The block, which may have moved. Never NULL.
 */

void *sp_realloc(void *ptr, size_t size);

/**
 * @brief One zeroed, collected object of type T.
 */

#define SP_NEW(T) ((T *)sp_alloc(sizeof(T)))

/**
 * @brief A zeroed, collected array of n objects of type T.
 */

#define SP_NEW_N(T, n) ((T *)sp_alloc(sizeof(T) * (size_t)(n)))

/**
 * @brief Address of a temporary T built from a braced initializer, for an
 *        options argument: SP_TEMP(struct sp_proc_opts, { .cwd = dir }).
 *
 * The temporary lives until the end of the full expression: the callee must
 * not keep the pointer.
 */

#define SP_TEMP(T, ...) (&static_cast<const T &>((T)__VA_ARGS__))

/**
 * @brief Root of the polymorphic classes.
 *
 * An Object lives in the collected heap like everything sp_alloc() gives:
 * new Derived() allocates it there, and nothing deletes it. Its destructor
 * is virtual so that a derived class may still own something else.
 */

class Object {
public:
	/**
	 * @brief Nothing to release: the collector reclaims the memory.
	 */

	virtual ~Object() {}

	/**
	 * @brief Allocates an object in the collected heap.
	 *
	 * @param size  Size of the object.
	 * @return Zeroed memory; never NULL.
	 */

	static void *operator new(size_t size);

	/**
	 * @brief Does nothing: the collector reclaims the memory.
	 *
	 * @param ptr  The object's memory.
	 */

	static void operator delete(void *ptr) {}
};

/**
 * @brief Pointer to the first element of a temporary array of T built from a
 *        braced list: SP_ARRAY(float, { 1, 0 }).
 *
 * The array lives until the end of the full expression.
 */

#define SP_ARRAY(T, ...) (const_cast<T *>(std::initializer_list<T>(__VA_ARGS__).begin()))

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

void sp_set_finalizer(void *obj, void (*fn)(void *obj, void *ctx), void *ctx);

/**
 * @brief Prints a fatal message on stderr and aborts.
 *
 * @param fmt  printf format of the message.
 * @param ...  Arguments of the format.
 */

[[noreturn]] void sp_panic(const char *fmt, ...) SP_PRINTF(1, 2);

/**
 * @brief An exception type: a name and its place in the hierarchy.
 *
 * Errors are recorded as a pending error for the calling thread: a failing
 * function returns its sentinel (NULL, -1, false), and a function whose
 * return value has no sentinel is followed by a sp_err() test. The caller
 * either handles the error and clears it, or returns its own sentinel and
 * leaves it pending.
 */

struct sp_exc_type {
	const char *name;               /**< Name shown in messages. */
	const struct sp_exc_type *base; /**< Parent type; NULL for BaseException. */
};

/**
 * @brief Declares the exception type Name.
 */

#define SP_EXC_DECLARE(Name) extern const struct sp_exc_type Name

/**
 * @brief Defines the exception type Name as a subtype of Base.
 */

#define SP_EXC_DEFINE(Name, Base) const struct sp_exc_type Name = { #Name, &Base }

/**
 * @brief The exception types; sp_core.cpp gives the base of each.
 */

SP_EXC_DECLARE(BaseException);
SP_EXC_DECLARE(Exception);
SP_EXC_DECLARE(KeyboardInterrupt);
SP_EXC_DECLARE(SystemExit);
SP_EXC_DECLARE(ArithmeticError);
SP_EXC_DECLARE(ZeroDivisionError);
SP_EXC_DECLARE(OverflowError);
SP_EXC_DECLARE(AssertionError);
SP_EXC_DECLARE(AttributeError);
SP_EXC_DECLARE(EOFError);
SP_EXC_DECLARE(ImportError);
SP_EXC_DECLARE(LookupError);
SP_EXC_DECLARE(IndexError);
SP_EXC_DECLARE(KeyError);
SP_EXC_DECLARE(MemoryError);
SP_EXC_DECLARE(NameError);
SP_EXC_DECLARE(OSError);
SP_EXC_DECLARE(FileNotFoundError);
SP_EXC_DECLARE(FileExistsError);
SP_EXC_DECLARE(PermissionError);
SP_EXC_DECLARE(IsADirectoryError);
SP_EXC_DECLARE(NotADirectoryError);
SP_EXC_DECLARE(InterruptedError);
SP_EXC_DECLARE(ProcessLookupError);
SP_EXC_DECLARE(ChildProcessError);
SP_EXC_DECLARE(BlockingIOError);
SP_EXC_DECLARE(TimeoutError);
SP_EXC_DECLARE(ConnectionError);
SP_EXC_DECLARE(BrokenPipeError);
SP_EXC_DECLARE(ConnectionRefusedError);
SP_EXC_DECLARE(ConnectionResetError);
SP_EXC_DECLARE(ConnectionAbortedError);
SP_EXC_DECLARE(RuntimeError);
SP_EXC_DECLARE(NotImplementedError);
SP_EXC_DECLARE(RecursionError);
SP_EXC_DECLARE(StopIteration);
SP_EXC_DECLARE(TypeError);
SP_EXC_DECLARE(ValueError);
SP_EXC_DECLARE(UnicodeError);
SP_EXC_DECLARE(UnicodeDecodeError);
SP_EXC_DECLARE(UnicodeEncodeError);
SP_EXC_DECLARE(JSONDecodeError);

struct sp_val;

/**
 * @brief Records a pending error for the calling thread.
 *
 * @param type  Exception type.
 * @param fmt   printf format of the message: the text the exception prints as.
 * @param ...   Arguments of the format.
 * @return Always NULL, so that a function can end with `return sp_raise(...)`.
 */

void *sp_raise(const struct sp_exc_type *type, const char *fmt, ...) SP_PRINTF(2, 3);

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
		    const char *fmt, ...) SP_PRINTF(3, 4);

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

void *sp_raise_errno(int err, const char *path);

/**
 * @brief sp_raise() for a function whose sentinel is -1.
 */

#define SP_RAISE_INT(...) (sp_raise(__VA_ARGS__), -1)

/**
 * @brief Tells whether the calling thread has a pending error.
 *
 * @return true when an error is pending.
 */

bool sp_err(void);

/**
 * @brief Tells whether the pending error is of a type or of one of its subtypes.
 *
 * @param type  Exception type to test against.
 * @return false when it is not, and when no error is pending.
 */

bool sp_err_is(const struct sp_exc_type *type);

/**
 * @brief Gives the type of the pending error.
 *
 * @return The type; NULL when no error is pending.
 */

const struct sp_exc_type *sp_err_type(void);

/**
 * @brief Gives the message of the pending error.
 *
 * @return The message; "" when no error is pending.
 */

const char *sp_err_msg(void);

/**
 * @brief Gives the errno value of the pending error.
 *
 * @return The value sp_raise_errno() recorded; 0 for any other error or none.
 */

int sp_err_errno(void);

/**
 * @brief Gives the attributes of the pending error.
 *
 * @return The payload sp_raise_with() recorded; NULL for any other error or none.
 */

struct sp_val *sp_err_payload(void);

/**
 * @brief Clears the pending error: the caller has handled it.
 */

void sp_err_clear(void);

/**
 * @brief Formats the pending error as "ValueError: message".
 *
 * @return The text; the type name alone when the message is empty, "" when no
 *         error is pending.
 */

const char *sp_err_format(void);

/**
 * @brief Formats the pending error as "ValueError('message')".
 *
 * @return The text; "ValueError()" when the message is empty, "" when no
 *         error is pending.
 */

const char *sp_err_repr(void);

/**
 * @brief Tells whether an exception type derives from another.
 *
 * @param type  Type to test.
 * @param base  Candidate ancestor.
 * @return true when type is base or one of its subtypes.
 */

bool sp_exc_issubclass(const struct sp_exc_type *type, const struct sp_exc_type *base);

/**
 * @brief A pending error set aside by sp_err_fetch().
 */

struct sp_err_state;

/**
 * @brief Sets the pending error aside and clears it.
 *
 * For cleanup that must run whether or not an error is pending: fetch, run
 * the cleanup, then sp_err_restore().
 *
 * @return The saved error; NULL when none was pending.
 */

struct sp_err_state *sp_err_fetch(void);

/**
 * @brief Makes an error saved by sp_err_fetch() pending again.
 *
 * @param state  The saved error; NULL leaves the pending state as it is.
 */

void sp_err_restore(struct sp_err_state *state);

/**
 * @brief Returns sentinel from the calling function when an error is pending.
 */

#define SP_PROPAGATE(sentinel)                  \
	do {                                    \
		if (sp_err())                   \
			return sentinel;        \
	} while (0)

/**
 * @brief Returns from the calling void function when an error is pending.
 */

#define SP_PROPAGATE_VOID()                     \
	do {                                    \
		if (sp_err())                   \
			return;                 \
	} while (0)

/**
 * @brief Makes SIGINT set a flag instead of ending the process.
 *
 * Blocking sp_ calls and long loops then call sp_check_interrupt() to turn
 * the flag into a pending error.
 */

void sp_sigint_install(void);

/**
 * @brief Tells whether a SIGINT is waiting to be handled.
 *
 * @return true when the flag is set.
 */

bool sp_sigint_pending(void);

/**
 * @brief Forgets a SIGINT that has not been handled.
 */

void sp_sigint_clear(void);

/**
 * @brief Turns a received SIGINT into a pending error and resets the flag.
 *
 * @return 0 when no SIGINT was received; -1 with a pending error otherwise.
 * @exception KeyboardInterrupt when the flag was set.
 */

int sp_check_interrupt(void);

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

int sp_thread_create(unsigned long *thread, void *(*fn)(void *), void *arg);

/**
 * @brief Waits for a thread to end.
 *
 * @param thread  Identifier from sp_thread_create().
 * @param result  Receives the value fn returned; may be NULL.
 * @return 0, or an errno value; no pending error is recorded.
 */

int sp_thread_join(unsigned long thread, void **result);

/**
 * @brief Lets a thread release its resources by itself when it ends.
 *
 * @param thread  Identifier from sp_thread_create().
 * @return 0, or an errno value; no pending error is recorded.
 */

int sp_thread_detach(unsigned long thread);

#endif
