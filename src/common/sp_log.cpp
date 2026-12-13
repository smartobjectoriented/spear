/* SPDX-License-Identifier: Apache-2.0 */
/* Logging: a registry of named loggers and one output shared by all of them. */

#include <common/sp_log.h>

#include <pthread.h>

#include <common/sp_coll.h>
#include <common/sp_str.h>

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

/**
 * @brief Returns the logger of a name: logging.getLogger(name).
 *
 * The same name always gives the same logger. "a.b" is a child of "a", and
 * every logger descends from the root.
 *
 * @param name  Dotted name; NULL or "" for the root logger.
 * @return The logger, never NULL.
 */

struct sp_logger *sp_log_get(const char *name)
{
	struct sp_logger *logger;

	if (sp_empty(name) || sp_streq(name, "root"))
		return &root_logger;

	pthread_mutex_lock(&log_lock);

	if (!loggers)
		loggers = sp_map_new();

	logger = static_cast<sp_logger*>(sp_map_get(loggers, name));

	if (!logger) {
		logger = SP_NEW(struct sp_logger);
		logger->name = sp_strdup(name);
		sp_map_set(loggers, logger->name, logger);
	}

	pthread_mutex_unlock(&log_lock);

	return logger;
}

/**
 * @brief Name of a logger.
 *
 * @param logger  Logger.
 * @return Its name, "root" for the root logger.
 */

const char *sp_logger_name(const struct sp_logger *logger)
{
	return logger->name;
}

/**
 * @brief Sets the level of one logger: logger.setLevel(level).
 *
 * @param logger  Logger.
 * @param level   Lowest level it lets through; SP_LOG_NOTSET to inherit again.
 */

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
		parent = static_cast<const sp_logger*>(sp_map_get(loggers, name));

		if (parent && parent->level)
			return parent->level;
	}

	return root_logger.level;
}

/**
 * @brief Level a logger really applies: logger.getEffectiveLevel().
 *
 * @param logger  Logger.
 * @return Its own level, else the one of the nearest ancestor that has one;
 *         the root starts at SP_LOG_WARNING.
 */

int sp_logger_effective_level(const struct sp_logger *logger)
{
	int level;

	pthread_mutex_lock(&log_lock);
	level = effective_level_locked(logger);
	pthread_mutex_unlock(&log_lock);

	return level;
}

/**
 * @brief Tells whether a record of this level would be processed.
 *
 * @param logger  Logger.
 * @param level   Level of the record.
 * @return true when level reaches the effective level.
 */

bool sp_logger_enabled_for(const struct sp_logger *logger, int level)
{
	return level >= sp_logger_effective_level(logger);
}

/**
 * @brief Name of a level: logging.getLevelName(level).
 *
 * @param level  Level.
 * @return "DEBUG", "INFO", "WARNING", "ERROR", "CRITICAL", "NOTSET", or
 *         "Level N" for another number.
 */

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

/**
 * @brief Logs one record from a va_list.
 *
 * @param logger  Logger.
 * @param level   Level of the record.
 * @param fmt     printf format of the message.
 * @param ap      Arguments of the format.
 */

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

/**
 * @brief Logs one record: logger.log(level, fmt, ...).
 *
 * @param logger  Logger.
 * @param level   Level of the record.
 * @param fmt     printf format of the message.
 */

void sp_logger_log(struct sp_logger *logger, int level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, level, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_DEBUG.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_debug(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_DEBUG, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_INFO.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_info(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_INFO, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_WARNING.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_warning(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_WARNING, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_ERROR.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_error(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_ERROR, fmt, ap);
	va_end(ap);
}

/**
 * @brief Logs at SP_LOG_CRITICAL.
 *
 * @param logger  Logger.
 * @param fmt     printf format of the message.
 */

void sp_logger_critical(struct sp_logger *logger, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_logger_vlog(logger, SP_LOG_CRITICAL, fmt, ap);
	va_end(ap);
}

/**
 * @brief Configures the output once: logging.basicConfig(level=level).
 *
 * Sets the root level and switches the output to "LEVEL:name:message" with
 * no level floor of its own. A second call changes nothing.
 *
 * @param level  Root level; SP_LOG_NOTSET keeps the current one.
 */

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

/**
 * @brief Sends the records to a function instead of stderr.
 *
 * @param sink  Receiver; NULL writes to stderr again.
 * @param ctx   Passed to sink.
 */

void sp_log_set_sink(sp_log_sink_fn sink, void *ctx)
{
	pthread_mutex_lock(&log_lock);
	log_sink = sink;
	log_sink_ctx = ctx;
	pthread_mutex_unlock(&log_lock);
}
