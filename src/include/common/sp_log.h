/* SPDX-License-Identifier: Apache-2.0 */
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

struct sp_logger;

/**
 * @brief Receives every formatted record instead of stderr.
 *
 * @param ctx   Context given to sp_log_set_sink().
 * @param line  Record, without the final newline.
 */

typedef void (*sp_log_sink_fn)(void *ctx, const char *line);

/**
 * @brief Returns the logger of a name: logging.getLogger(name).
 *
 * The same name always gives the same logger. "a.b" is a child of "a", and
 * every logger descends from the root.
 *
 * @param name  Dotted name; NULL or "" for the root logger.
 * @return The logger, never NULL.
 */

struct sp_logger *sp_log_get(const char *name);

/**
 * @brief Name of a logger.
 *
 * @param logger  Logger.
 * @return Its name, "root" for the root logger.
 */

const char *sp_logger_name(const struct sp_logger *logger);

/**
 * @brief Sets the level of one logger: logger.setLevel(level).
 *
 * @param logger  Logger.
 * @param level   Lowest level it lets through; SP_LOG_NOTSET to inherit again.
 */

void sp_logger_set_level(struct sp_logger *logger, int level);

/**
 * @brief Level a logger really applies: logger.getEffectiveLevel().
 *
 * @param logger  Logger.
 * @return Its own level, else the one of the nearest ancestor that has one;
 *         the root starts at SP_LOG_WARNING.
 */

int sp_logger_effective_level(const struct sp_logger *logger);

/**
 * @brief Tells whether a record of this level would be processed.
 *
 * @param logger  Logger.
 * @param level   Level of the record.
 * @return true when level reaches the effective level.
 */

bool sp_logger_enabled_for(const struct sp_logger *logger, int level);

/**
 * @brief Logs one record: logger.log(level, fmt, ...).
 *
 * @param logger  Logger.
 * @param level   Level of the record.
 * @param fmt     printf format of the message.
 */

void sp_logger_log(struct sp_logger *logger, int level, const char *fmt, ...) SP_PRINTF(3, 4);

/**
 * @brief Logs one record from a va_list.
 *
 * @param logger  Logger.
 * @param level   Level of the record.
 * @param fmt     printf format of the message.
 * @param ap      Arguments of the format.
 */

void sp_logger_vlog(struct sp_logger *logger, int level, const char *fmt, va_list ap);

/**
 * @brief Logs at SP_LOG_DEBUG.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_debug(struct sp_logger *logger, const char *fmt, ...) SP_PRINTF(2, 3);

/**
 * @brief Logs at SP_LOG_INFO.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_info(struct sp_logger *logger, const char *fmt, ...) SP_PRINTF(2, 3);

/**
 * @brief Logs at SP_LOG_WARNING.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_warning(struct sp_logger *logger, const char *fmt, ...) SP_PRINTF(2, 3);

/**
 * @brief Logs at SP_LOG_ERROR.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_error(struct sp_logger *logger, const char *fmt, ...) SP_PRINTF(2, 3);

/**
 * @brief Logs at SP_LOG_CRITICAL.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_critical(struct sp_logger *logger, const char *fmt, ...) SP_PRINTF(2, 3);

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
