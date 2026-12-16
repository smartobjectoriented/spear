/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Logging: named loggers in a dotted hierarchy, filtered by level, written
 * to stderr.
 *
 * Only WARNING and above is written, as the bare message on a line of its
 * own.
 */

#ifndef SP_LOG_H
#define SP_LOG_H

#include <common/sp_core.h>

class Logger;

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

#endif
