/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Logging: a registry of named loggers and one output shared by all of them. */

#include <common/sp_log.h>

#include <pthread.h>

#include <common/sp_coll.h>
#include <common/sp_str.h>

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static Logger root_logger = { "root", SP_LOG_WARNING, true };
static Map *loggers; /* name -> Logger */

/**
 * @brief Returns the logger of a name: logging.getLogger(name).
 *
 * The same name always gives the same logger. "a.b" is a child of "a", and
 * every logger descends from the root.
 *
 * @param name  Dotted name; NULL or "" for the root logger.
 * @return The logger, never NULL.
 */

Logger *sp_log_get(const char *name)
{
	Logger *logger;

	if (sp_empty(name) || sp_streq(name, "root"))
		return &root_logger;

	pthread_mutex_lock(&log_lock);

	if (!loggers)
		loggers = Map::create();

	logger = static_cast<Logger*>(loggers->get(name));

	if (!logger) {
		logger = SP_NEW(Logger);
		logger->name = sp_strdup(name);
		loggers->set(logger->name, logger);
	}

	pthread_mutex_unlock(&log_lock);

	return logger;
}

/**
 * @brief Name of a logger.
 *
 * @return Its name, "root" for the root logger.
 */

const char *Logger::get_name() const
{
	return this->name;
}

/**
 * @brief Effective level, with the registry lock held.
 *
 * @param logger  Logger.
 * @return The level of the logger or of its nearest ancestor that has one.
 */

static int effective_level_locked(const Logger *logger)
{
	char *name;
	char *dot;

	if (logger->level || logger->is_root)
		return logger->level;

	name = sp_strdup(logger->name);

	while ((dot = strrchr(name, '.')) != NULL) {
		const Logger *parent;

		*dot = '\0';
		parent = static_cast<const Logger*>(loggers->get(name));

		if (parent && parent->level)
			return parent->level;
	}

	return root_logger.level;
}

/**
 * @brief Logs one record from a va_list.
 *
 * @param level   Level of the record.
 * @param fmt     printf format of the message.
 * @param ap      Arguments of the format.
 */

void Logger::vlog(int level, const char *fmt, va_list ap)
{
	const char *line;
	bool wanted;

	pthread_mutex_lock(&log_lock);
	wanted = level >= effective_level_locked(this);

	/* The only output is a last resort that starts at WARNING. */

	if (level < SP_LOG_WARNING)
		wanted = false;

	pthread_mutex_unlock(&log_lock);

	if (!wanted)
		return;

	line = sp_vfmt(fmt, ap);

	/* One write per record keeps the lines of concurrent threads whole. */

	line = sp_cat(line, "\n", NULL);
	flockfile(stderr);
	fputs(line, stderr);
	fflush(stderr);
	funlockfile(stderr);
}

/**
 * @brief Logs one record: logger.log(level, fmt, ...).
 *
 * @param level   Level of the record.
 * @param fmt     printf format of the message.
 */

void Logger::log(int level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	this->vlog(level, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_DEBUG.
 *
 * @param fmt     printf format of the message.
 */

void Logger::debug(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	this->vlog(SP_LOG_DEBUG, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_INFO.
 *
 * @param fmt     printf format of the message.
 */

void Logger::info(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	this->vlog(SP_LOG_INFO, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_WARNING.
 *
 * @param fmt     printf format of the message.
 */

void Logger::warning(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	this->vlog(SP_LOG_WARNING, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_ERROR.
 *
 * @param fmt     printf format of the message.
 */

void Logger::error(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	this->vlog(SP_LOG_ERROR, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_CRITICAL.
 *
 * @param fmt     printf format of the message.
 */

void Logger::critical(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	this->vlog(SP_LOG_CRITICAL, fmt, ap);
	va_end(ap);
}
