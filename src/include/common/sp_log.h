/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Logging: named loggers in a dotted hierarchy, filtered by level, written
 * to stderr.
 *
 * Without any configuration only WARNING and above is written, as the bare
 * message on a line of its own. After sp_log_basic_config() every record
 * that passes its logger's level is written as "LEVEL:name:message".
 */

#ifndef SP_LOG_H
#define SP_LOG_H

#include <common/sp_core.h>

class Logger;

/**
 * @brief Receives every formatted record instead of stderr.
 *
 * @param ctx   Context given to sp_log_set_sink().
 * @param line  Record, without the final newline.
 */

typedef void (*sp_log_sink_fn)(void *ctx, const char *line);

/**
 * @brief Severity of a record; any other positive number is a level too.
 */

enum sp_log_level {
	SP_LOG_NOTSET = 0, /**< Inherit the level of the nearest configured ancestor. */
	SP_LOG_DEBUG = 10,
	SP_LOG_INFO = 20,
	SP_LOG_WARNING = 30,
	SP_LOG_ERROR = 40,
	SP_LOG_CRITICAL = 50,
};

/**
 * @brief Returns the logger of a name: logging.getLogger(name).
 *
 * The same name always gives the same logger. "a.b" is a child of "a", and
 * every logger descends from the root.
 *
 * @param name  Dotted name; NULL or "" for the root logger.
 * @return The logger, never NULL.
 */

Logger *sp_log_get(const char *name);

/**
 * @brief One named logger.
 */

class Logger {
public:
	const char *name; /**< Dotted name, "root" for the root. */
	int level;        /**< Own level, SP_LOG_NOTSET to inherit. */
	bool is_root;

	/**
	 * @brief Name of a logger.
	 *
	 * @return Its name, "root" for the root logger.
	 */

	const char *get_name() const;

	/**
	 * @brief Sets the level of one logger: logger.setLevel(level).
	 *
	 * @param level   Lowest level it lets through; SP_LOG_NOTSET to inherit again.
	 */

	void set_level(int level);

	/**
	 * @brief Level a logger really applies: logger.getEffectiveLevel().
	 *
	 * @return Its own level, else the one of the nearest ancestor that has one;
	 *         the root starts at SP_LOG_WARNING.
	 */

	int effective_level() const;

	/**
	 * @brief Tells whether a record of this level would be processed.
	 *
	 * @param level   Level of the record.
	 * @return true when level reaches the effective level.
	 */

	bool enabled_for(int level) const;

	/**
	 * @brief Logs one record: logger.log(level, fmt, ...).
	 *
	 * @param level   Level of the record.
	 * @param fmt     printf format of the message.
	 */

	void log(int level, const char *fmt, ...) SP_PRINTF(3, 4);

	/**
	 * @brief Logs one record from a va_list.
	 *
	 * @param level   Level of the record.
	 * @param fmt     printf format of the message.
	 * @param ap      Arguments of the format.
	 */

	void vlog(int level, const char *fmt, va_list ap);

	/**
	 * @brief Logs at SP_LOG_DEBUG.
	 *
	 * @param fmt     printf format of the message.
	 */

	void debug(const char *fmt, ...) SP_PRINTF(2, 3);

	/**
	 * @brief Logs at SP_LOG_INFO.
	 *
	 * @param fmt     printf format of the message.
	 */

	void info(const char *fmt, ...) SP_PRINTF(2, 3);

	/**
	 * @brief Logs at SP_LOG_WARNING.
	 *
	 * @param fmt     printf format of the message.
	 */

	void warning(const char *fmt, ...) SP_PRINTF(2, 3);

	/**
	 * @brief Logs at SP_LOG_ERROR.
	 *
	 * @param fmt     printf format of the message.
	 */

	void error(const char *fmt, ...) SP_PRINTF(2, 3);

	/**
	 * @brief Logs at SP_LOG_CRITICAL.
	 *
	 * @param fmt     printf format of the message.
	 */

	void critical(const char *fmt, ...) SP_PRINTF(2, 3);
};

/**
 * @brief Configures the output once: logging.basicConfig(level=level).
 *
 * Sets the root level and switches the output to "LEVEL:name:message" with
 * no level floor of its own. A second call changes nothing.
 *
 * @param level  Root level; SP_LOG_NOTSET keeps the current one.
 */

void sp_log_basic_config(int level);

/**
 * @brief Name of a level: logging.getLevelName(level).
 *
 * @param level  Level.
 * @return "DEBUG", "INFO", "WARNING", "ERROR", "CRITICAL", "NOTSET", or
 *         "Level N" for another number.
 */

const char *sp_log_level_name(int level);

/**
 * @brief Sends the records to a function instead of stderr.
 *
 * @param sink  Receiver; NULL writes to stderr again.
 * @param ctx   Passed to sink.
 */

void sp_log_set_sink(sp_log_sink_fn sink, void *ctx);

#endif
