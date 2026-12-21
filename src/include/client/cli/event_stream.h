/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The session as a stream of events, for a program that shows it.
 *
 * With --events, the standard output carries one JSON object per line instead
 * of a terminal's text, and the standard input carries the operator's
 * messages the same way. An editor's panel is the usual reader. The protocol
 * is described in doc/source/using/events.rst.
 */

#ifndef CLI_EVENT_STREAM_H
#define CLI_EVENT_STREAM_H

#include <common/sp.h>

/**
 * @brief Version of the protocol, in the `session` event.
 */

#define EVENT_STREAM_PROTOCOL 1

/**
 * @brief Files longer than this are named in an event without their text.
 */

#define EVENT_STREAM_FILE_BYTES (1024 * 1024)

/**
 * @brief Tells whether the session is a stream of events.
 *
 * @return True after event_stream_start().
 */

bool event_stream_on(void);

/**
 * @brief Turns the session into a stream of events.
 *
 * The descriptors of the protocol are moved out of reach of the programs the
 * session runs: what those print becomes text events, and they read nothing.
 *
 * @return 0, or -1 with a pending error.
 * @exception OSError when the descriptors cannot be set up.
 */

int event_stream_start(void);

/**
 * @brief Sends one event; does nothing when the stream is off.
 *
 * Text printed before it is sent first.
 *
 * @param type   Type of the event.
 * @param event  Its fields, a dict this call completes; NULL for none.
 */

void event_stream_emit(const char *type, sp_val *event);

/**
 * @brief Says whether the session waits for a message or works on one.
 *
 * @param busy  Whether it works.
 */

void event_stream_state(bool busy);

/**
 * @brief Waits for the next request of the operator's program.
 *
 * @return The request, a dict with its `type`; NULL with a pending error.
 * @exception EOFError when the input ended.
 */

sp_val *event_stream_read(void);

/**
 * @brief Asks the operator to approve an action.
 *
 * @param prompt  The question, in terminal styles or without.
 * @return True when approved; false too when the turn is interrupted or the
 *         input ended.
 */

bool event_stream_confirm(const char *prompt);

/**
 * @brief Tells whether the operator's program is an editor SPEARKA may act in.
 *
 * @return True once the program said so.
 */

bool event_stream_has_editor(void);

/**
 * @brief Asks the operator's editor for one action and waits for its answer.
 *
 * The editor asks the operator to approve it when the session's mode says so:
 * the question is theirs, not this side's.
 *
 * @param action     The action.
 * @param arguments  Its arguments, a dict.
 * @return The answer, a dict with `status` and `text`; NULL when the turn was
 *         interrupted or the input ended.
 */

sp_val *event_stream_editor(const char *action, const sp_val *arguments);

/**
 * @brief Attaches the change of a file to the next question.
 *
 * @param path   The file; NULL forgets the change attached before.
 * @param after  The text it would hold.
 */

void event_stream_propose(const char *path, const char *after);

/**
 * @brief The text a file holds before a write, for event_stream_changed().
 *
 * @param path  The file.
 * @return Its text; NULL when the stream is off, the file does not exist or
 *         its text is not sent.
 */

char *event_stream_text_of(const char *path);

/**
 * @brief Reports a file the session changed.
 *
 * @param path    The file.
 * @param before  Its text before; NULL when it did not exist.
 */

void event_stream_changed(const char *path, const char *before);

#endif
