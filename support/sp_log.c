/* SPDX-License-Identifier: Apache-2.0 */
/* Logging: a registry of named loggers and one output shared by all of them. */

#include "sp_log.h"

#include <pthread.h>

#include "sp_coll.h"
#include "sp_str.h"

/**
 * @brief One named logger.
 */

struct sp_logger {
	const char *name; /**< Dotted name, "root" for the root. */
	int level;        /**< Own level, SP_LOG_NOTSET to inherit. */
	bool is_root;
};

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sp_logger root_logger = { "root", SP_LOG_WARNING, true };
static struct sp_map *loggers; /* name -> struct sp_logger */
static bool configured;
static sp_log_sink_fn log_sink;
static void *log_sink_ctx;

struct sp_logger *sp_log_get(const char *name)
{
	struct sp_logger *logger;

	if (sp_empty(name) || sp_streq(name, "root"))
		return &root_logger;

	pthread_mutex_lock(&log_lock);

	if (!loggers)
		loggers = sp_map_new();

	logger = sp_map_get(loggers, name);

	if (!logger) {
		logger = SP_NEW(struct sp_logger);
		logger->name = sp_strdup(name);
		sp_map_set(loggers, logger->name, logger);
	}

	pthread_mutex_unlock(&log_lock);

	return logger;
}

const char *sp_logger_name(const struct sp_logger *logger)
{
	return logger->name;
}

void sp_logger_set_level(struct sp_logger *logger, int level)
{
	pthread_mutex_lock(&log_lock);
	logger->level = level;
	pthread_mutex_unlock(&log_lock);
}

/**
 * @brief Effective level, with the registry lock held.
 *
 * @param logger  Logger.
 * @return The level of the logger or of its nearest ancestor that has one.
 */

static int effective_level_locked(const struct sp_logger *logger)
{
	char *name;
	char *dot;

	if (logger->level || logger->is_root)
		return logger->level;

	name = sp_strdup(logger->name);

	while ((dot = strrchr(name, '.')) != NULL) {
		const struct sp_logger *parent;

		*dot = '\0';
		parent = sp_map_get(loggers, name);

		if (parent && parent->level)
			return parent->level;
	}

	return root_logger.level;
}

int sp_logger_effective_level(const struct sp_logger *logger)
{
	int level;

	pthread_mutex_lock(&log_lock);
	level = effective_level_locked(logger);
	pthread_mutex_unlock(&log_lock);

	return level;
}

bool sp_logger_enabled_for(const struct sp_logger *logger, int level)
{
	return level >= sp_logger_effective_level(logger);
}

const char *sp_log_level_name(int level)
{
	switch (level) {
	case SP_LOG_NOTSET:
		return "NOTSET";
	case SP_LOG_DEBUG:
		return "DEBUG";
	case SP_LOG_INFO:
		return "INFO";
	case SP_LOG_WARNING:
		return "WARNING";
	case SP_LOG_ERROR:
		return "ERROR";
	case SP_LOG_CRITICAL:
		return "CRITICAL";
	default:
		return sp_fmt("Level %d", level);
	}
}

void sp_logger_vlog(struct sp_logger *logger, int level, const char *fmt, va_list ap)
{
	sp_log_sink_fn sink;
	void *sink_ctx;
	const char *line;
	bool wanted;
	bool prefixed;

	pthread_mutex_lock(&log_lock);
	wanted = level >= effective_level_locked(logger);

	/* Unconfigured, the only output is a last resort that starts at WARNING. */

	if (!configured && level < SP_LOG_WARNING)
		wanted = false;

	prefixed = configured;
	sink = log_sink;
	sink_ctx = log_sink_ctx;
	pthread_mutex_unlock(&log_lock);

	if (!wanted)
		return;

	line = sp_vfmt(fmt, ap);

	if (prefixed)
		line = sp_fmt("%s:%s:%s", sp_log_level_name(level), logger->name, line);

	if (sink) {
		sink(sink_ctx, line);

		return;
	}

	/* One write per record keeps the lines of concurrent threads whole. */

	line = sp_cat(line, "\n", NULL);
	flockfile(stderr);
	fputs(line, stderr);
	fflush(stderr);
	funlockfile(stderr);
}

void sp_logger_log(struct sp_logger *logger, int level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, level, fmt, ap);
	va_end(ap);
}

void sp_logger_debug(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_DEBUG, fmt, ap);
	va_end(ap);
}

void sp_logger_info(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_INFO, fmt, ap);
	va_end(ap);
}

void sp_logger_warning(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_WARNING, fmt, ap);
	va_end(ap);
}

void sp_logger_error(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_ERROR, fmt, ap);
	va_end(ap);
}

void sp_logger_critical(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_CRITICAL, fmt, ap);
	va_end(ap);
}

void sp_log_basic_config(int level)
{
	pthread_mutex_lock(&log_lock);

	if (!configured) {
		configured = true;

		if (level != SP_LOG_NOTSET)
			root_logger.level = level;
	}

	pthread_mutex_unlock(&log_lock);
}

void sp_log_set_sink(sp_log_sink_fn sink, void *ctx)
{
	pthread_mutex_lock(&log_lock);
	log_sink = sink;
	log_sink_ctx = ctx;
	pthread_mutex_unlock(&log_lock);
}
