/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Threads and their synchronisation: locks, reentrant locks, conditions,
 * events, a FIFO queue and thread objects that can be joined with a timeout.
 *
 * Timeouts are seconds. SP_NO_TIMEOUT waits without limit; a value of zero
 * or less does not wait at all. A wait made by the main thread notices
 * Ctrl-C: it then returns false with KeyboardInterrupt pending, so test
 * sp_err() where the main thread may wait for long. Other threads are never
 * interrupted.
 *
 * Objects are collected like everything else; nothing is destroyed by hand.
 */

#ifndef SP_THREAD_H
#define SP_THREAD_H

#include <common/sp_core.h>

#ifndef SP_NO_TIMEOUT
#define SP_NO_TIMEOUT (__builtin_inf())
#endif

struct sp_lock;
struct sp_rlock;
struct sp_cond;
struct sp_event;
struct sp_queue;
struct sp_thread;

/**
 * @brief Body of a thread.
 *
 * An error left pending when it returns is reported on stderr and dropped.
 *
 * @param ctx  Context given to sp_thread_new().
 */

typedef void (*sp_thread_target_fn)(void *ctx);

/**
 * @brief Creates an unlocked lock: threading.Lock().
 *
 * The lock has no owner: any thread may release it.
 *
 * @return The lock.
 */

struct sp_lock *sp_lock_new(void);

/**
 * @brief Takes the lock, waiting as long as needed.
 *
 * Never fails and is not interrupted by Ctrl-C: critical sections are short.
 *
 * @param lock  Lock.
 */

void sp_lock_acquire(struct sp_lock *lock);

/**
 * @brief Takes the lock unless it stays held for the whole timeout.
 *
 * A timeout of 0 is acquire(blocking=False).
 *
 * @param lock     Lock.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when the lock was taken.
 */

bool sp_lock_acquire_timeout(struct sp_lock *lock, double timeout);

/**
 * @brief Releases the lock.
 *
 * @param lock  Lock.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "release unlocked lock" when it is not held.
 */

int sp_lock_release(struct sp_lock *lock);

/**
 * @brief Tells whether the lock is held by anyone.
 *
 * @param lock  Lock.
 * @return true when it is held.
 */

bool sp_lock_locked(struct sp_lock *lock);

/**
 * @brief Creates a reentrant lock: threading.RLock().
 *
 * @return The lock.
 */

struct sp_rlock *sp_rlock_new(void);

/**
 * @brief Takes the reentrant lock; its owner may take it again.
 *
 * @param lock  Lock.
 */

void sp_rlock_acquire(struct sp_rlock *lock);

/**
 * @brief Undoes one sp_rlock_acquire().
 *
 * @param lock  Lock.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "cannot release un-acquired lock" when the calling
 *            thread does not own it.
 */

int sp_rlock_release(struct sp_rlock *lock);

/**
 * @brief Creates a condition with its own reentrant lock: threading.Condition().
 *
 * @return The condition.
 */

struct sp_cond *sp_cond_new(void);

/**
 * @brief Takes the lock of the condition (entering `with cond:`).
 *
 * @param cond  Condition.
 */

void sp_cond_acquire(struct sp_cond *cond);

/**
 * @brief Releases the lock of the condition (leaving `with cond:`).
 *
 * @param cond  Condition.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "cannot release un-acquired lock".
 */

int sp_cond_release(struct sp_cond *cond);

/**
 * @brief Waits to be notified: cond.wait(timeout).
 *
 * The lock is released while waiting, however many times it was taken, and
 * held again when the call returns, whatever the outcome. There is no
 * spurious wake-up: true means a notification was received.
 *
 * @param cond     Condition, locked by the caller.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when notified; false on timeout or with a pending error.
 * @exception RuntimeError "cannot wait on un-acquired lock".
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_cond_wait(struct sp_cond *cond, double timeout);

/**
 * @brief Wakes up to n waiting threads: cond.notify(n).
 *
 * @param cond  Condition, locked by the caller.
 * @param n     Number of waiters to wake.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "cannot notify on un-acquired lock".
 */

int sp_cond_notify(struct sp_cond *cond, size_t n);

/**
 * @brief Wakes every waiting thread: cond.notify_all().
 *
 * @param cond  Condition, locked by the caller.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "cannot notify on un-acquired lock".
 */

int sp_cond_notify_all(struct sp_cond *cond);

/**
 * @brief Creates a cleared event: threading.Event().
 *
 * @return The event.
 */

struct sp_event *sp_event_new(void);

/**
 * @brief Sets the flag and wakes every thread waiting for it.
 *
 * @param event  Event.
 */

void sp_event_set(struct sp_event *event);

/**
 * @brief Clears the flag.
 *
 * @param event  Event.
 */

void sp_event_clear(struct sp_event *event);

/**
 * @brief Reads the flag.
 *
 * @param event  Event.
 * @return true when the event is set.
 */

bool sp_event_is_set(struct sp_event *event);

/**
 * @brief Waits until the flag is set: event.wait(timeout).
 *
 * @param event    Event.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when the flag is set; false on timeout or with a pending error.
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_event_wait(struct sp_event *event, double timeout);

/**
 * @brief Creates an unbounded FIFO queue: queue.Queue().
 *
 * @return The queue.
 */

struct sp_queue *sp_queue_new(void);

/**
 * @brief Appends an item; NULL is an item like any other.
 *
 * @param queue  Queue.
 * @param item   Item.
 */

void sp_queue_put(struct sp_queue *queue, void *item);

/**
 * @brief Removes the oldest item, waiting for one: queue.get(timeout=timeout).
 *
 * A false return without a pending error is the queue staying empty for the
 * whole timeout (queue.Empty). A timeout of 0 is get_nowait().
 *
 * @param queue    Queue.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @param item     Receives the item; may be NULL.
 * @return true when an item was removed.
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_queue_get(struct sp_queue *queue, double timeout, void **item);

/**
 * @brief Number of items waiting: queue.qsize().
 *
 * @param queue  Queue.
 * @return The number of items.
 */

size_t sp_queue_len(struct sp_queue *queue);

/**
 * @brief Describes a thread without starting it: threading.Thread(...).
 *
 * @param target  Body of the thread.
 * @param ctx     Passed to target.
 * @param name    Name of the thread; NULL gives "Thread-N".
 * @param daemon  true for a thread the process does not wait for when it
 *                exits; a thread that is not a daemon is joined at exit.
 * @return The thread.
 */

struct sp_thread *sp_thread_new(sp_thread_target_fn target, void *ctx, const char *name,
				bool daemon);

/**
 * @brief Starts the thread.
 *
 * @param thread  Thread.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "threads can only be started once", or
 *            "can't start new thread" when the system refuses.
 */

int sp_thread_start(struct sp_thread *thread);

/**
 * @brief Creates and starts a thread in one call.
 *
 * @param target  Body of the thread.
 * @param ctx     Passed to target.
 * @param name    Name of the thread; NULL gives "Thread-N".
 * @param daemon  As sp_thread_new().
 * @return The running thread; NULL with a pending error.
 * @exception RuntimeError "can't start new thread".
 */

struct sp_thread *sp_thread_spawn(sp_thread_target_fn target, void *ctx, const char *name,
				  bool daemon);

/**
 * @brief Waits for the thread to end: thread.join(timeout).
 *
 * Named so because sp_thread_join() is the low-level join of sp_core.h. Pass
 * SP_NO_TIMEOUT for a plain join().
 *
 * @param thread   Thread.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when the thread has ended, which is `not thread.is_alive()`
 *         after the join; false on timeout or with a pending error.
 * @exception RuntimeError "cannot join thread before it is started" or
 *            "cannot join current thread".
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_thread_join_timeout(struct sp_thread *thread, double timeout);

/**
 * @brief Tells whether the thread is running.
 *
 * @param thread  Thread.
 * @return true from sp_thread_start() until its body returns.
 */

bool sp_thread_is_alive(struct sp_thread *thread);

/**
 * @brief Name of the thread.
 *
 * @param thread  Thread.
 * @return Its name.
 */

const char *sp_thread_name(const struct sp_thread *thread);

/**
 * @brief Tells whether the thread is a daemon.
 *
 * @param thread  Thread.
 * @return The daemon flag given at creation.
 */

bool sp_thread_daemon(const struct sp_thread *thread);

/**
 * @brief The calling thread: threading.current_thread().
 *
 * Compare the result by pointer. The main thread is named "MainThread"; a
 * thread that was not created by this module gets an object named "Dummy-N".
 *
 * @return The thread object of the caller, never NULL.
 */

struct sp_thread *sp_thread_current(void);

#endif
