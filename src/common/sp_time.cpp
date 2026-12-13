/* SPDX-License-Identifier: Apache-2.0 */
/* Clocks, sleeping, broken-down times and date-time values. */

#include <common/sp_time.h>

#include <ctype.h>
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>
#include <strings.h>

#include <common/sp_str.h>

#define US_PER_SEC INT64_C(1000000)
#define US_PER_DAY (INT64_C(86400) * US_PER_SEC)

static locale_t c_locale;
static pthread_once_t c_locale_once = PTHREAD_ONCE_INIT;

/**
 * @brief Creates the C locale used for the names of days and months.
 */

static void c_locale_init(void)
{
	c_locale = newlocale(LC_ALL_MASK, "C", (locale_t)0);
}

/**
 * @brief Reads a clock in nanoseconds.
 *
 * @param clock  Clock identifier.
 * @return The clock's value.
 */

static int64_t clock_ns(clockid_t clock)
{
	struct timespec ts;

	clock_gettime(clock, &ts);

	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/**
 * @brief Current time in seconds since the epoch.
 *
 * @return The time, with sub-second precision.
 */

double sp_time_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/**
 * @brief Current time in nanoseconds since the epoch.
 *
 * @return The time.
 */

int64_t sp_time_ns(void)
{
	return clock_ns(CLOCK_REALTIME);
}

/**
 * @brief Seconds of a clock that never goes back, for measuring intervals.
 *
 * @return The clock's value; only differences are meaningful.
 */

double sp_time_monotonic(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/**
 * @brief sp_time_monotonic() in nanoseconds.
 *
 * @return The clock's value.
 */

int64_t sp_time_monotonic_ns(void)
{
	return clock_ns(CLOCK_MONOTONIC);
}

/**
 * @brief Seconds of the highest-resolution clock, for timing code.
 *
 * @return The clock's value; only differences are meaningful.
 */

double sp_time_perf_counter(void)
{
	return sp_time_monotonic();
}

/**
 * @brief sp_time_perf_counter() in nanoseconds.
 *
 * @return The clock's value.
 */

int64_t sp_time_perf_counter_ns(void)
{
	return clock_ns(CLOCK_MONOTONIC);
}

/**
 * @brief Suspends the calling thread, waking up early for SIGINT.
 *
 * Other signals do not shorten the sleep.
 *
 * @param seconds  Duration.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "sleep length must be non-negative".
 * @exception KeyboardInterrupt when SIGINT arrived before or during the sleep.
 */

int sp_time_sleep(double seconds)
{
	int64_t deadline;

	if (isnan(seconds))
		return SP_RAISE_INT(&ValueError, "Invalid value NaN (not a number)");

	if (seconds < 0)
		return SP_RAISE_INT(&ValueError, "sleep length must be non-negative");

	if (sp_check_interrupt() < 0)
		return -1;

	deadline = clock_ns(CLOCK_MONOTONIC) + (int64_t)(seconds * 1e9);

	for (;;) {
		int64_t left = deadline - clock_ns(CLOCK_MONOTONIC);
		struct timespec ts;

		if (left <= 0)
			return 0;

		ts.tv_sec = (time_t)(left / 1000000000);
		ts.tv_nsec = (long)(left % 1000000000);

		if (nanosleep(&ts, NULL) == 0)
			return 0;

		if (sp_check_interrupt() < 0)
			return -1;
	}
}

/**
 * @brief Converts a timestamp to a time_t, dropping the fraction.
 *
 * @param when  Seconds since the epoch.
 * @param out   Receives the whole seconds, rounded towards minus infinity.
 * @return 0, or -1 with a pending error.
 */

static int to_time_t(double when, time_t *out)
{
	double fl;

	if (isnan(when))
		return SP_RAISE_INT(&ValueError, "Invalid value NaN (not a number)");

	fl = floor(when);

	if (fl < -9.2e18 || fl > 9.2e18)
		return SP_RAISE_INT(&OverflowError, "timestamp out of range for platform time_t");

	*out = (time_t)fl;

	return 0;
}

/**
 * @brief Breaks a time down in the local time zone.
 *
 * The fraction of a second is dropped (rounded towards minus infinity).
 *
 * @param when  Seconds since the epoch.
 * @param out   Receives the fields, tm_gmtoff and tm_zone included.
 * @return 0, or -1 with a pending error.
 * @exception OverflowError "timestamp out of range for platform time_t".
 */

int sp_time_localtime(double when, struct tm *out)
{
	time_t t;

	if (to_time_t(when, &t) < 0)
		return -1;

	if (!localtime_r(&t, out))
		return SP_RAISE_INT(&OverflowError, "timestamp out of range for platform time_t");

	return 0;
}

/**
 * @brief Breaks a time down in UTC; tm_zone is "GMT", as %Z prints it.
 *
 * @param when  Seconds since the epoch.
 * @param out   Receives the fields.
 * @return 0, or -1 with a pending error.
 * @exception OverflowError "timestamp out of range for platform time_t".
 */

int sp_time_gmtime(double when, struct tm *out)
{
	time_t t;

	if (to_time_t(when, &t) < 0)
		return -1;

	if (!gmtime_r(&t, out))
		return SP_RAISE_INT(&OverflowError, "timestamp out of range for platform time_t");

	return 0;
}

/**
 * @brief Seconds since the epoch of a local broken-down time.
 *
 * A tm_isdst of -1 lets the system find whether summer time applies.
 *
 * @param tm  Fields; the input is not modified.
 * @return The time; -1 with a pending error (test sp_err()).
 * @exception OverflowError "mktime argument out of range".
 */

double sp_time_mktime(const struct tm *tm)
{
	struct tm copy = *tm;
	time_t t;

	copy.tm_wday = -1;
	t = mktime(&copy);

	if (t == (time_t)-1 && copy.tm_wday == -1) {
		sp_raise(&OverflowError, "mktime argument out of range");

		return -1;
	}

	return (double)t;
}

/**
 * @brief Formats a broken-down time with strftime() directives.
 *
 * @param fmt  Format.
 * @param tm   Fields, as given by sp_time_localtime() or sp_time_gmtime().
 * @return The text.
 */

char *sp_time_strftime_tm(const char *fmt, const struct tm *tm)
{
	char *marked = sp_cat(fmt ? fmt : "", "\x01", NULL);
	size_t cap = 256, n;

	pthread_once(&c_locale_once, c_locale_init);

	/* The marker makes an empty result distinguishable from a too small buffer. */

	for (;;) {
		char *buf = static_cast<char*>(sp_alloc_atomic(cap));

		n = c_locale ? strftime_l(buf, cap, marked, tm, c_locale) : strftime(buf, cap, marked, tm);

		if (n > 0) {
			buf[n - 1] = '\0';

			return buf;
		}

		cap *= 2;
	}
}

/**
 * @brief Formats a moment with strftime() directives, in local time or UTC.
 *
 * sp_time_strftime(fmt, sp_time_now(), true) formats the current local time.
 *
 * @param fmt    Format.
 * @param when   Seconds since the epoch.
 * @param local  Local time zone; false is UTC.
 * @return The text; NULL with a pending error.
 * @exception OverflowError when when is out of range.
 */

char *sp_time_strftime(const char *fmt, double when, bool local)
{
	struct tm tm;

	if ((local ? sp_time_localtime(when, &tm) : sp_time_gmtime(when, &tm)) < 0)
		return NULL;

	return sp_time_strftime_tm(fmt, &tm);
}

/**
 * @brief Days from 1970-01-01 to a date of the proleptic Gregorian calendar.
 *
 * @param y  Year.
 * @param m  Month, 1 to 12.
 * @param d  Day of the month.
 * @return The number of days, negative before 1970.
 */

static int64_t days_from_civil(int64_t y, int m, int d)
{
	int64_t era, yoe, doy, doe;

	y -= m <= 2;
	era = (y >= 0 ? y : y - 399) / 400;
	yoe = y - era * 400;
	doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

	return era * 146097 + doe - 719468;
}

/**
 * @brief Date of a number of days from 1970-01-01.
 *
 * @param z  Days.
 * @param y  Receives the year.
 * @param m  Receives the month, 1 to 12.
 * @param d  Receives the day of the month.
 */

static void civil_from_days(int64_t z, int64_t *y, int *m, int *d)
{
	int64_t era, doe, yoe, doy, mp;

	z += 719468;
	era = (z >= 0 ? z : z - 146096) / 146097;
	doe = z - era * 146097;
	yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	mp = (5 * doy + 2) / 153;
	*d = (int)(doy - (153 * mp + 2) / 5 + 1);
	*m = (int)(mp < 10 ? mp + 3 : mp - 9);
	*y = yoe + era * 400 + (*m <= 2);
}

/**
 * @brief Whether a year is a leap year.
 *
 * @param y  Year.
 * @return true for a leap year.
 */

static bool is_leap(int64_t y)
{
	return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

/**
 * @brief Number of days of a month.
 *
 * @param y  Year.
 * @param m  Month, 1 to 12.
 * @return The length of the month.
 */

static int month_days(int64_t y, int m)
{
	static const int len[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	return m == 2 && is_leap(y) ? 29 : len[m - 1];
}

/**
 * @brief Floor division.
 *
 * @param a  Dividend.
 * @param b  Positive divisor.
 * @return a / b rounded towards minus infinity.
 */

static int64_t floor_div(int64_t a, int64_t b)
{
	return a / b - (a % b < 0);
}

/**
 * @brief Whether a wall-clock time lies between years 1 and 9999.
 *
 * @param wall  Microseconds since 1970-01-01 on the value's clock.
 * @return true when in range.
 */

static bool wall_in_range(int64_t wall)
{
	return wall >= days_from_civil(1, 1, 1) * US_PER_DAY &&
	       wall < days_from_civil(10000, 1, 1) * US_PER_DAY;
}

/**
 * @brief Builds a date-time from its fields, checking each.
 *
 * @param year    1 to 9999.
 * @param month   1 to 12.
 * @param day     1 to the length of the month.
 * @param hour    0 to 23.
 * @param minute  0 to 59.
 * @param second  0 to 59.
 * @param us      0 to 999999.
 * @param aware   Attach the offset.
 * @param offset  UTC offset in seconds, strictly between -86400 and 86400.
 * @param out     Receives the value.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "year 0 is out of range", "month must be in 1..12",
 *            "day is out of range for month", "hour must be in 0..23", ...
 */

int sp_datetime_make(int year, int month, int day, int hour, int minute, int second, int us,
		     bool aware, int32_t offset, struct sp_datetime *out)
{
	int64_t wall;

	if (year < 1 || year > 9999)
		return SP_RAISE_INT(&ValueError, "year %d is out of range", year);

	if (month < 1 || month > 12)
		return SP_RAISE_INT(&ValueError, "month must be in 1..12");

	if (day < 1 || day > month_days(year, month))
		return SP_RAISE_INT(&ValueError, "day is out of range for month");

	if (hour < 0 || hour > 23)
		return SP_RAISE_INT(&ValueError, "hour must be in 0..23");

	if (minute < 0 || minute > 59)
		return SP_RAISE_INT(&ValueError, "minute must be in 0..59");

	if (second < 0 || second > 59)
		return SP_RAISE_INT(&ValueError, "second must be in 0..59");

	if (us < 0 || us > 999999)
		return SP_RAISE_INT(&ValueError, "microsecond must be in 0..999999");

	if (aware && (offset <= -86400 || offset >= 86400))
		return SP_RAISE_INT(&ValueError, "offset must be a timedelta strictly between "
				    "-timedelta(hours=24) and timedelta(hours=24).");

	wall = days_from_civil(year, month, day) * US_PER_DAY +
	       ((int64_t)hour * 3600 + minute * 60 + second) * US_PER_SEC + us;
	out->aware = aware;
	out->offset = aware ? offset : 0;
	out->us = aware ? wall - (int64_t)offset * US_PER_SEC : wall;
	out->tzname = NULL;

	return 0;
}

/**
 * @brief Naive local date-time of an instant.
 *
 * @param instant  Microseconds since the epoch.
 * @param out      Receives the value.
 * @return 0, or -1 with a pending error.
 */

static int local_naive(int64_t instant, struct sp_datetime *out)
{
	time_t t = (time_t)floor_div(instant, US_PER_SEC);
	struct tm tm;

	if (!localtime_r(&t, &tm))
		return SP_RAISE_INT(&OverflowError, "timestamp out of range for platform time_t");

	out->us = instant + (int64_t)tm.tm_gmtoff * US_PER_SEC;
	out->offset = 0;
	out->aware = false;
	out->tzname = NULL;

	if (!wall_in_range(out->us))
		return SP_RAISE_INT(&ValueError, "year %d is out of range", tm.tm_year + 1900);

	return 0;
}

/**
 * @brief Aware UTC date-time of an instant.
 *
 * @param instant  Microseconds since the epoch.
 * @return The value.
 */

static struct sp_datetime utc_aware(int64_t instant)
{
	struct sp_datetime dt = { instant, 0, true, "UTC" };

	return dt;
}

/**
 * @brief The current date-time.
 *
 * @param utc  An aware value in UTC; false gives the naive local time.
 * @return The value.
 */

struct sp_datetime sp_datetime_now(bool utc)
{
	int64_t instant = floor_div(clock_ns(CLOCK_REALTIME), 1000);
	struct sp_datetime dt;

	if (utc)
		return utc_aware(instant);

	if (local_naive(instant, &dt) < 0) {
		sp_err_clear();

		return utc_aware(instant);
	}

	return dt;
}

/**
 * @brief The current UTC date-time as a naive value.
 *
 * @return The value.
 */

struct sp_datetime sp_datetime_utcnow(void)
{
	struct sp_datetime dt = { floor_div(clock_ns(CLOCK_REALTIME), 1000), 0, false, NULL };

	return dt;
}

/**
 * @brief The date-time of a timestamp.
 *
 * The timestamp is rounded to the microsecond, halves to even.
 *
 * @param when  Seconds since the epoch.
 * @param utc   An aware value in UTC; false gives the naive local time.
 * @param out   Receives the value.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "year 10000 is out of range".
 * @exception OverflowError "timestamp out of range for platform time_t".
 */

int sp_datetime_fromtimestamp(double when, bool utc, struct sp_datetime *out)
{
	double intpart, frac;
	int64_t instant;

	if (isnan(when))
		return SP_RAISE_INT(&ValueError, "Invalid value NaN (not a number)");

	frac = modf(when, &intpart);
	frac = nearbyint(frac * 1e6);

	if (frac >= 1e6) {
		frac -= 1e6;
		intpart += 1.0;
	} else if (frac < 0) {
		frac += 1e6;
		intpart -= 1.0;
	}

	if (intpart < -9.2e12 || intpart > 9.2e12)
		return SP_RAISE_INT(&OverflowError, "timestamp out of range for platform time_t");

	instant = (int64_t)intpart * US_PER_SEC + (int64_t)frac;

	if (!utc)
		return local_naive(instant, out);

	if (!wall_in_range(instant)) {
		int64_t y;
		int m, d;

		civil_from_days(floor_div(instant, US_PER_DAY), &y, &m, &d);

		return SP_RAISE_INT(&ValueError, "year %lld is out of range", (long long)y);
	}

	*out = utc_aware(instant);

	return 0;
}

/**
 * @brief Instant of a naive value read as local time, in seconds.
 *
 * @param dt  Naive value.
 * @return Whole seconds since the epoch.
 */

static int64_t naive_local_seconds(const struct sp_datetime *dt)
{
	struct tm tm;
	int us;

	sp_datetime_fields(dt, &tm, &us);
	tm.tm_isdst = -1;

	return (int64_t)mktime(&tm);
}

/**
 * @brief Seconds since the epoch of a date-time.
 *
 * A naive value is taken as local time.
 *
 * @param dt  Value.
 * @return The timestamp.
 */

double sp_datetime_timestamp(const struct sp_datetime *dt)
{
	if (dt->aware)
		return (double)dt->us / 1e6;

	return (double)naive_local_seconds(dt) + (double)(dt->us - floor_div(dt->us, US_PER_SEC) *
							  US_PER_SEC) / 1e6;
}

/**
 * @brief Converts a date-time to UTC or to the local time zone.
 *
 * A naive value is taken as local time first. The result is aware.
 *
 * @param dt   Value.
 * @param utc  Convert to UTC; false converts to the local zone and its offset.
 * @return The converted value.
 */

struct sp_datetime sp_datetime_astimezone(const struct sp_datetime *dt, bool utc)
{
	int64_t instant = dt->us;
	struct sp_datetime out;
	struct tm tm;
	time_t t;

	if (!dt->aware)
		instant = naive_local_seconds(dt) * US_PER_SEC +
			  (dt->us - floor_div(dt->us, US_PER_SEC) * US_PER_SEC);

	if (utc)
		return utc_aware(instant);

	t = (time_t)floor_div(instant, US_PER_SEC);

	if (!localtime_r(&t, &tm))
		return utc_aware(instant);

	out.us = instant;
	out.offset = (int32_t)tm.tm_gmtoff;
	out.aware = true;
	out.tzname = sp_strdup(tm.tm_zone ? tm.tm_zone : "");

	return out;
}

/**
 * @brief Name of the zone of an aware value.
 *
 * @param dt  Aware value.
 * @return Its name, or "UTC" followed by the signed offset.
 */

static const char *zone_name(const struct sp_datetime *dt)
{
	int32_t off = dt->offset < 0 ? -dt->offset : dt->offset;
	char sign = dt->offset < 0 ? '-' : '+';

	if (dt->tzname)
		return dt->tzname;

	if (!dt->offset)
		return "UTC";

	if (off % 60)
		return sp_fmt("UTC%c%02d:%02d:%02d", sign, off / 3600, off / 60 % 60, off % 60);

	return sp_fmt("UTC%c%02d:%02d", sign, off / 3600, off / 60 % 60);
}

/**
 * @brief Fields of a date-time on its own clock.
 *
 * @param dt  Value.
 * @param tm  Receives year to second, tm_wday, tm_yday, tm_gmtoff and tm_zone;
 *            tm_isdst is -1.
 * @param us  Receives the microseconds; may be NULL.
 */

void sp_datetime_fields(const struct sp_datetime *dt, struct tm *tm, int *us)
{
	int64_t wall = dt->aware ? dt->us + (int64_t)dt->offset * US_PER_SEC : dt->us;
	int64_t days = floor_div(wall, US_PER_DAY), rest = wall - days * US_PER_DAY, y;
	int m, d;

	civil_from_days(days, &y, &m, &d);
	memset(tm, 0, sizeof(*tm));
	tm->tm_year = (int)(y - 1900);
	tm->tm_mon = m - 1;
	tm->tm_mday = d;
	tm->tm_hour = (int)(rest / (3600 * US_PER_SEC));
	tm->tm_min = (int)(rest / (60 * US_PER_SEC) % 60);
	tm->tm_sec = (int)(rest / US_PER_SEC % 60);
	tm->tm_wday = (int)(((days % 7) + 11) % 7);
	tm->tm_yday = (int)(days - days_from_civil(y, 1, 1));
	tm->tm_isdst = -1;
	tm->tm_gmtoff = dt->aware ? dt->offset : 0;
	tm->tm_zone = dt->aware ? zone_name(dt) : "";

	if (us)
		*us = (int)(rest % US_PER_SEC);
}

/**
 * @brief Writes a UTC offset as "+HH" + sep + "MM", with seconds when not whole minutes.
 *
 * @param buf     Destination.
 * @param offset  Offset in seconds.
 * @param sep     Separator between the fields, "" or ":".
 */

static void add_offset(struct sp_buf *buf, int32_t offset, const char *sep)
{
	int32_t off = offset < 0 ? -offset : offset;

	sp_buf_addf(buf, "%c%02d%s%02d", offset < 0 ? '-' : '+', off / 3600, sep, off / 60 % 60);

	if (off % 60)
		sp_buf_addf(buf, "%s%02d", sep, off % 60);
}

/**
 * @brief ISO 8601 text of a date-time: "2024-05-01T12:30:00.250000+00:00".
 *
 * The microseconds are left out when they are 0 under timespec "auto", and
 * the offset is written for an aware value only.
 *
 * @param dt        Value.
 * @param sep       Character between date and time, usually 'T'.
 * @param timespec  "auto", "hours", "minutes", "seconds", "milliseconds" or
 *                  "microseconds"; NULL is "auto".
 * @return The text; NULL with a pending error.
 * @exception ValueError "Unknown timespec value".
 */

char *sp_datetime_isoformat(const struct sp_datetime *dt, char sep, const char *timespec)
{
	struct sp_buf *buf = sp_buf_new();
	struct tm tm;
	int us;

	sp_datetime_fields(dt, &tm, &us);

	if (!timespec || sp_streq(timespec, "auto"))
		timespec = us ? "microseconds" : "seconds";

	sp_buf_addf(buf, "%04d-%02d-%02d%c%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, sep,
		    tm.tm_hour);

	if (sp_streq(timespec, "minutes"))
		sp_buf_addf(buf, ":%02d", tm.tm_min);
	else if (sp_streq(timespec, "seconds"))
		sp_buf_addf(buf, ":%02d:%02d", tm.tm_min, tm.tm_sec);
	else if (sp_streq(timespec, "milliseconds"))
		sp_buf_addf(buf, ":%02d:%02d.%03d", tm.tm_min, tm.tm_sec, us / 1000);
	else if (sp_streq(timespec, "microseconds"))
		sp_buf_addf(buf, ":%02d:%02d.%06d", tm.tm_min, tm.tm_sec, us);
	else if (!sp_streq(timespec, "hours"))
		return static_cast<char*>(sp_raise(&ValueError, "Unknown timespec value"));

	if (dt->aware)
		add_offset(buf, dt->offset, ":");

	return sp_buf_str(buf);
}

/**
 * @brief ISO 8601 text of the date part: "2024-05-01".
 *
 * @param dt  Value.
 * @return The text.
 */

char *sp_datetime_date_isoformat(const struct sp_datetime *dt)
{
	struct tm tm;

	sp_datetime_fields(dt, &tm, NULL);

	return sp_fmt("%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

/**
 * @brief Today's local date in ISO 8601: "2024-05-01".
 *
 * @return The text.
 */

char *sp_date_today_isoformat(void)
{
	struct sp_datetime dt = sp_datetime_now(false);

	return sp_datetime_date_isoformat(&dt);
}

/**
 * @brief The current date-time in ISO 8601, in one call.
 *
 * sp_datetime_now_iso(true, "seconds") gives "2024-05-01T12:30:00+00:00".
 *
 * @param utc       Aware UTC value; false is the naive local time.
 * @param timespec  As sp_datetime_isoformat(); NULL is "auto".
 * @return The text; NULL with a pending error.
 * @exception ValueError "Unknown timespec value".
 */

char *sp_datetime_now_iso(bool utc, const char *timespec)
{
	struct sp_datetime dt = sp_datetime_now(utc);

	return sp_datetime_isoformat(&dt, 'T', timespec);
}

/**
 * @brief Reads a run of exactly n ASCII digits.
 *
 * @param s    Text.
 * @param n    Number of digits.
 * @param out  Receives the value.
 * @return true when the n characters are digits.
 */

static bool digits(const char *s, size_t n, int *out)
{
	size_t i;

	*out = 0;

	for (i = 0; i < n; i++) {
		if (s[i] < '0' || s[i] > '9')
			return false;

		*out = *out * 10 + (s[i] - '0');
	}

	return true;
}

/**
 * @brief Parses the date part of an ISO 8601 string.
 *
 * Only the form is checked here; the ranges of month and day are checked
 * when the value is built, with their own messages.
 *
 * @param s    Date text.
 * @param n    Its length.
 * @param ymd  Receives year, month and day.
 * @return true when the text has the form of a date.
 */

static bool iso_date(const char *s, size_t n, int ymd[3])
{
	int y, m, d, w, wd = 1;
	bool ext = n > 4 && s[4] == '-';
	size_t pos = ext ? 5 : 4;

	if (n < 7 || !digits(s, 4, &y))
		return false;

	if (s[pos] == 'W') {
		int64_t jan4, monday, yy;
		int jan1_wd;

		if (!digits(s + pos + 1, 2, &w))
			return false;

		pos += 3;

		if (pos < n) {
			if (ext && s[pos++] != '-')
				return false;

			if (pos + 1 != n || !digits(s + pos, 1, &wd) || wd < 1 || wd > 7)
				return false;
		} else if (pos != n) {
			return false;
		}

		jan1_wd = (int)(((days_from_civil(y, 1, 1) + 3) % 7 + 7) % 7) + 1;

		if (w < 1 || w > 53 || (w == 53 && !(jan1_wd == 4 || (jan1_wd == 3 && is_leap(y)))))
			return false;

		jan4 = days_from_civil(y, 1, 4);
		monday = jan4 - (((jan4 + 3) % 7 + 7) % 7);
		civil_from_days(monday + (int64_t)(w - 1) * 7 + (wd - 1), &yy, &ymd[1], &ymd[2]);
		ymd[0] = (int)yy;

		return true;
	}

	if (!digits(s + pos, 2, &m))
		return false;

	pos += 2;

	if (ext && s[pos++] != '-')
		return false;

	if (pos + 2 != n || !digits(s + pos, 2, &d))
		return false;

	ymd[0] = y;
	ymd[1] = m;
	ymd[2] = d;

	return true;
}

/**
 * @brief Parses "HH[:MM[:SS[.f...]]]" or its basic form into four fields.
 *
 * @param s     Text.
 * @param n     Its length.
 * @param comp  Receives hour, minute, second and microsecond.
 * @return true on success.
 */

static bool iso_hms(const char *s, size_t n, int comp[4])
{
	bool has_sep = false;
	size_t pos = 0, i;
	int c;

	comp[0] = comp[1] = comp[2] = comp[3] = 0;

	for (c = 0; c < 3; c++) {
		if (n - pos < 2 || !digits(s + pos, 2, &comp[c]))
			return false;

		pos += 2;

		if (c == 0)
			has_sep = pos < n && s[pos] == ':';

		if (pos >= n || c >= 2)
			break;

		if (has_sep && s[pos] != ':')
			return false;

		pos += has_sep;
	}

	if (pos < n) {
		size_t take;
		int frac;

		if (s[pos] != '.' && s[pos] != ',')
			return false;

		pos++;
		take = n - pos < 6 ? n - pos : 6;

		if (!take || !digits(s + pos, take, &frac))
			return false;

		for (i = take; i < 6; i++)
			frac *= 10;

		for (i = pos + take; i < n; i++)
			if (s[i] < '0' || s[i] > '9')
				return false;

		comp[3] = frac;
	}

	return true;
}

/**
 * @brief Parses the time part of an ISO 8601 string, offset included.
 *
 * As for the date, only the form is checked.
 *
 * @param s       Time text.
 * @param n       Its length.
 * @param comp    Receives hour, minute, second and microsecond.
 * @param aware   Receives whether an offset was given.
 * @param offset  Receives the offset in seconds.
 * @return true when the text has the form of a time.
 */

static bool iso_time(const char *s, size_t n, int comp[4], bool *aware, int32_t *offset)
{
	const char *tz = NULL;
	size_t tlen = n, i;
	int tzc[4];

	*aware = false;
	*offset = 0;

	if (n < 2)
		return false;

	for (i = 0; i < n && !tz; i++)
		if (s[i] == '-')
			tz = s + i;

	for (i = 0; i < n && !tz; i++)
		if (s[i] == '+')
			tz = s + i;

	for (i = 0; i < n && !tz; i++)
		if (s[i] == 'Z')
			tz = s + i;

	if (tz)
		tlen = (size_t)(tz - s);

	if (!iso_hms(s, tlen, comp))
		return false;

	if (tz && *tz == 'Z' && tlen + 1 == n) {
		*aware = true;
	} else if (tz) {
		size_t zlen = n - tlen - 1;

		if (zlen == 0 || zlen == 1 || zlen == 3 || !iso_hms(tz + 1, zlen, tzc))
			return false;

		*aware = true;
		*offset = (tzc[0] * 3600 + tzc[1] * 60 + tzc[2]) * (*tz == '-' ? -1 : 1);
	}

	return true;
}

/**
 * @brief Parses ISO 8601 text as the date-time constructor from it does.
 *
 * Accepts "YYYY-MM-DD", "YYYYMMDD" and week dates "YYYY-Www[-D]", followed
 * by any separator character and a time "HH[:MM[:SS[.f...]]]" or
 * "HHMM[SS[.f...]]" ("," also starts the fraction; digits past the sixth
 * are dropped), then "Z" or an offset "+HH[:MM[:SS[.ffffff]]]".
 *
 * @param text  Text to parse.
 * @param out   Receives the value; aware when an offset was given.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "Invalid isoformat string: '...'" for a malformed
 *            text; a field out of range gets the message of
 *            sp_datetime_make(), such as "month must be in 1..12".
 */

int sp_datetime_fromisoformat(const char *text, struct sp_datetime *out)
{
	const char *s = text ? text : "";
	size_t n = strlen(s), sep;
	int ymd[3], comp[4] = { 0, 0, 0, 0 };
	bool aware = false;
	int32_t offset = 0;

	if (n < 7)
		goto invalid;

	/* Where the date ends depends on its form: extended, basic or week date. */

	if (s[4] == '-')
		sep = s[5] == 'W' ? (n > 8 && s[8] == '-' ? 10 : 8) : 10;
	else
		sep = s[4] == 'W' ? (n > 7 && s[7] >= '0' && s[7] <= '9' ? 8 : 7) : 8;

	if (sep > n)
		goto invalid;

	if (!iso_date(s, sep, ymd))
		goto invalid;

	if (sep + 1 < n && !iso_time(s + sep + 1, n - sep - 1, comp, &aware, &offset))
		goto invalid;

	if (sep + 1 == n)
		goto invalid;

	return sp_datetime_make(ymd[0], ymd[1], ymd[2], comp[0], comp[1], comp[2], comp[3], aware,
				offset, out);

invalid:
	return SP_RAISE_INT(&ValueError, "Invalid isoformat string: %s", sp_repr(s));
}

/**
 * @brief Formats a date-time with strftime() directives.
 *
 * %f is the microseconds on six digits, %z the offset "+HHMM" ("" for a
 * naive value), %:z the offset "+HH:MM" and %Z the zone name ("UTC" for
 * offset 0, "UTC+01:00" for an unnamed offset, "" for a naive value).
 *
 * @param dt   Value.
 * @param fmt  Format.
 * @return The text.
 */

char *sp_datetime_strftime(const struct sp_datetime *dt, const char *fmt)
{
	struct sp_buf *buf = sp_buf_new();
	const char *p;
	struct tm tm;
	int us;

	sp_datetime_fields(dt, &tm, &us);

	for (p = fmt ? fmt : ""; *p; p++) {
		if (*p != '%' || !p[1]) {
			sp_buf_addc(buf, *p);
			continue;
		}

		p++;

		if (*p == 'f') {
			sp_buf_addf(buf, "%06d", us);
		} else if (*p == 'z') {
			if (dt->aware)
				add_offset(buf, dt->offset, "");
		} else if (*p == ':' && p[1] == 'z') {
			p++;

			if (dt->aware)
				add_offset(buf, dt->offset, ":");
		} else if (*p == 'Z') {
			if (dt->aware)
				sp_buf_add(buf, sp_replace(zone_name(dt), "%", "%%"));
		} else {
			sp_buf_addc(buf, '%');
			sp_buf_addc(buf, *p);
		}
	}

	return sp_time_strftime_tm(sp_buf_str(buf), &tm);
}

static const char *const day_names[] = {
	"monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"
};

static const char *const month_names[] = {
	"january", "february", "march", "april", "may", "june", "july", "august",
	"september", "october", "november", "december"
};

/** Fields collected while a strptime format is matched. */

struct ptime {
	int year, month, day, hour, minute, second, us, julian, weekday;
	int hour12;		/**< %I value, -1 when absent. */
	int ampm;		/**< 0 for AM, 1 for PM, -1 when absent. */
	int isdst;
	bool has_year2;		/**< The year came from %y. */
	bool has_gmtoff;
	long gmtoff;
	const char *zone;
};

/**
 * @brief Whether a directive of the format is one the parser knows.
 *
 * @param c  Character after "%".
 * @return true when supported.
 */

static bool known_directive(char c)
{
	return c && strchr("YymdHIMSfjpbBaAzZ%", c);
}

/**
 * @brief Whether a run of digits is an acceptable value for a numeric directive.
 *
 * @param c      Directive.
 * @param len    Number of digits.
 * @param value  Their value.
 * @return true when the directive's pattern accepts it.
 */

static bool num_ok(char c, size_t len, int value)
{
	switch (c) {
	case 'd':
		return len == 2 ? value >= 1 && value <= 31 : value >= 1;
	case 'm':
	case 'I':
		return len == 2 ? value >= 1 && value <= 12 : value >= 1;
	case 'H':
		return len == 2 ? value <= 23 : true;
	case 'M':
		return len == 2 ? value <= 59 : true;
	case 'S':
		return len == 2 ? value <= 61 : true;
	case 'j':
		return len == 3 ? value >= 1 && value <= 366 : value >= 1;
	default:
		return true;
	}
}

/**
 * @brief Longest and shortest digit runs a numeric directive accepts.
 *
 * @param c       Directive.
 * @param maxlen  Receives the longest run.
 * @param minlen  Receives the shortest run.
 * @return true for a numeric directive.
 */

static bool num_width(char c, size_t *maxlen, size_t *minlen)
{
	switch (c) {
	case 'Y':
		*maxlen = *minlen = 4;
		return true;
	case 'y':
		*maxlen = *minlen = 2;
		return true;
	case 'f':
		*maxlen = 6;
		*minlen = 1;
		return true;
	case 'j':
		*maxlen = 3;
		*minlen = 1;
		return true;
	case 'd':
	case 'm':
	case 'H':
	case 'I':
	case 'M':
	case 'S':
		*maxlen = 2;
		*minlen = 1;
		return true;
	default:
		return false;
	}
}

/**
 * @brief Stores the value of a numeric directive.
 *
 * @param pt     Fields.
 * @param c      Directive.
 * @param s      Its digits.
 * @param len    Number of digits.
 * @param value  Their value.
 */

static void num_store(struct ptime *pt, char c, const char *s, size_t len, int value)
{
	size_t i;

	switch (c) {
	case 'Y':
		pt->year = value;
		pt->has_year2 = false;
		break;
	case 'y':
		pt->year = value <= 68 ? value + 2000 : value + 1900;
		pt->has_year2 = true;
		break;
	case 'm':
		pt->month = value;
		break;
	case 'd':
		pt->day = value;
		break;
	case 'H':
		pt->hour = value;
		break;
	case 'I':
		pt->hour12 = value;
		break;
	case 'M':
		pt->minute = value;
		break;
	case 'S':
		pt->second = value;
		break;
	case 'j':
		pt->julian = value;
		break;
	case 'f':
		for (i = len; i < 6; i++)
			value *= 10;

		pt->us = value;
		break;
	}

	(void)s;
}

/**
 * @brief Matches a list of names at the start of the text, case-insensitively.
 *
 * @param s      Text.
 * @param names  Candidates.
 * @param n      Number of candidates.
 * @param abbr   Match the first three letters only.
 * @param len    Receives the length matched.
 * @return Index of the matching name, or -1.
 */

static int match_name(const char *s, const char *const *names, size_t n, bool abbr, size_t *len)
{
	size_t i;

	for (i = 0; i < n; i++) {
		size_t l = abbr ? 3 : strlen(names[i]);

		if (strncasecmp(s, names[i], l) == 0) {
			*len = l;

			return (int)i;
		}
	}

	return -1;
}

/**
 * @brief Matches the format from fi against the text from ti, backtracking.
 *
 * @param fmt   Format.
 * @param fi    Offset in the format.
 * @param text  Text.
 * @param ti    Offset in the text.
 * @param pt    Fields, filled as directives match.
 * @param end   Receives where the match ended in the text.
 * @return true when the rest of the format matched.
 */

static bool pmatch(const char *fmt, size_t fi, const char *text, size_t ti, struct ptime *pt,
		   size_t *end)
{
	struct ptime saved;
	size_t len, maxlen, minlen;
	char c;
	int idx;

	if (!fmt[fi]) {
		*end = ti;

		return true;
	}

	if (sp_cp_isspace((unsigned char)fmt[fi])) {
		size_t k = ti;

		while (sp_cp_isspace((unsigned char)fmt[fi]))
			fi++;

		while (text[k] && sp_cp_isspace((unsigned char)text[k]))
			k++;

		/* One or more spaces, the most first. */

		for (; k > ti; k--)
			if (pmatch(fmt, fi, text, k, pt, end))
				return true;

		return false;
	}

	if (fmt[fi] != '%') {
		if (tolower((unsigned char)fmt[fi]) != tolower((unsigned char)text[ti]))
			return false;

		return pmatch(fmt, fi + 1, text, ti + 1, pt, end);
	}

	c = fmt[fi + 1];
	saved = *pt;

	if (num_width(c, &maxlen, &minlen)) {
		for (len = maxlen; len >= minlen; len--) {
			int value;

			if (!digits(text + ti, len, &value) || !num_ok(c, len, value))
				continue;

			num_store(pt, c, text + ti, len, value);

			if (pmatch(fmt, fi + 2, text, ti + len, pt, end))
				return true;

			*pt = saved;
		}

		/* A day may also be written as a space and one digit. */

		if (c == 'd' && text[ti] == ' ' && text[ti + 1] >= '1' && text[ti + 1] <= '9') {
			pt->day = text[ti + 1] - '0';

			if (pmatch(fmt, fi + 2, text, ti + 2, pt, end))
				return true;

			*pt = saved;
		}

		return false;
	}

	switch (c) {
	case '%':
		return text[ti] == '%' && pmatch(fmt, fi + 2, text, ti + 1, pt, end);
	case 'p':
		if (strncasecmp(text + ti, "am", 2) && strncasecmp(text + ti, "pm", 2))
			return false;

		pt->ampm = tolower((unsigned char)text[ti]) == 'p';

		if (pmatch(fmt, fi + 2, text, ti + 2, pt, end))
			return true;

		*pt = saved;

		return false;
	case 'A':
	case 'a':
	case 'B':
	case 'b': {
		bool day = c == 'A' || c == 'a';
		bool full;

		/* Full names are tried before abbreviations, as the longer alternative. */

		for (full = c == 'A' || c == 'B'; ; full = false) {
			idx = day ? match_name(text + ti, day_names, 7, !full, &len)
				  : match_name(text + ti, month_names, 12, !full, &len);

			if (idx >= 0) {
				if (day)
					pt->weekday = idx;
				else
					pt->month = idx + 1;

				if (pmatch(fmt, fi + 2, text, ti + len, pt, end))
					return true;

				*pt = saved;
			}

			if (!full)
				return false;
		}
	}
	case 'z': {
		const char *s = text + ti;
		int hh, mm, ss = 0, frac = 0;
		size_t k = 3;

		if (*s == 'Z') {
			pt->has_gmtoff = true;
			pt->gmtoff = 0;

			if (pmatch(fmt, fi + 2, text, ti + 1, pt, end))
				return true;

			*pt = saved;

			return false;
		}

		if ((*s != '+' && *s != '-') || !digits(s + 1, 2, &hh))
			return false;

		if (s[k] == ':')
			k++;

		if (!digits(s + k, 2, &mm) || mm > 59)
			return false;

		k += 2;

		if ((s[k] == ':' && digits(s + k + 1, 2, &ss)) || digits(s + k, 2, &ss)) {
			k += s[k] == ':' ? 3 : 2;

			if (s[k] == '.' && s[k + 1] >= '0' && s[k + 1] <= '9') {
				size_t f = 0;

				k++;

				while (f < 6 && s[k] >= '0' && s[k] <= '9') {
					frac = frac * 10 + (s[k++] - '0');
					f++;
				}
			}
		}

		pt->has_gmtoff = true;
		pt->gmtoff = (long)(hh * 3600 + mm * 60 + ss) * (*s == '-' ? -1 : 1);
		(void)frac;

		if (pmatch(fmt, fi + 2, text, ti + k, pt, end))
			return true;

		*pt = saved;

		return false;
	}
	case 'Z': {
		const char *zones[4] = { "utc", "gmt", tzname[0], tzname[1] };
		size_t i, best = 0;
		int which = -1;

		tzset();

		for (i = 0; i < 4; i++) {
			size_t l = zones[i] ? strlen(zones[i]) : 0;

			if (l > best && strncasecmp(text + ti, zones[i], l) == 0) {
				best = l;
				which = (int)i;
			}
		}

		if (which < 0)
			return false;

		pt->zone = sp_strndup(text + ti, best);
		pt->isdst = which < 2 ? 0 : which == 2 ? 0 : 1;

		if (pmatch(fmt, fi + 2, text, ti + best, pt, end))
			return true;

		*pt = saved;

		return false;
	}
	default:
		return false;
	}
}

/**
 * @brief Matches a strptime format and computes the date it denotes.
 *
 * @param text  Text to parse.
 * @param fmt   Format.
 * @param pt    Receives the fields, completed and checked.
 * @return 0, or -1 with a pending error.
 */

static int ptime_parse(const char *text, const char *fmt, struct ptime *pt)
{
	size_t end, i;

	text = text ? text : "";
	fmt = fmt ? fmt : "";

	for (i = 0; fmt[i]; i++) {
		if (fmt[i] != '%')
			continue;

		if (!fmt[i + 1])
			return SP_RAISE_INT(&ValueError, "stray %% in format '%s'", fmt);

		if (!known_directive(fmt[i + 1]))
			return SP_RAISE_INT(&ValueError, "'%c' is a bad directive in format '%s'",
					    fmt[i + 1], fmt);

		i++;
	}

	memset(pt, 0, sizeof(*pt));
	pt->year = 1900;
	pt->month = 1;
	pt->day = 1;
	pt->julian = -1;
	pt->weekday = -1;
	pt->hour12 = -1;
	pt->ampm = -1;
	pt->isdst = -1;

	if (!pmatch(fmt, 0, text, 0, pt, &end))
		return SP_RAISE_INT(&ValueError, "time data %s does not match format %s",
				    sp_repr(text), sp_repr(fmt));

	if (text[end])
		return SP_RAISE_INT(&ValueError, "unconverted data remains: %s", text + end);

	if (pt->hour12 >= 0) {
		pt->hour = pt->hour12;

		if (pt->ampm == 1) {
			if (pt->hour != 12)
				pt->hour += 12;
		} else if (pt->hour == 12) {
			pt->hour = 0;
		}
	}

	if (pt->julian >= 0) {
		int64_t y;

		civil_from_days(days_from_civil(pt->year, 1, 1) + pt->julian - 1, &y, &pt->month,
				&pt->day);
		pt->year = (int)y;
	} else if (pt->day > month_days(pt->year, pt->month)) {
		return SP_RAISE_INT(&ValueError, "day is out of range for month");
	}

	return 0;
}

/**
 * @brief Writes parsed fields into a struct tm.
 *
 * @param pt   Parsed fields.
 * @param out  Receives them, with C conventions for tm_wday and tm_yday.
 */

static void ptime_to_tm(const struct ptime *pt, struct tm *out)
{
	int64_t days = days_from_civil(pt->year, pt->month, pt->day);

	memset(out, 0, sizeof(*out));
	out->tm_year = pt->year - 1900;
	out->tm_mon = pt->month - 1;
	out->tm_mday = pt->day;
	out->tm_hour = pt->hour;
	out->tm_min = pt->minute;
	out->tm_sec = pt->second;
	out->tm_yday = (int)(days - days_from_civil(pt->year, 1, 1));
	out->tm_wday = pt->weekday >= 0 ? (pt->weekday + 1) % 7 : (int)(((days % 7) + 11) % 7);
	out->tm_isdst = pt->isdst;
	out->tm_gmtoff = pt->has_gmtoff ? pt->gmtoff : 0;
	out->tm_zone = pt->zone;
}

/**
 * @brief Parses a time with strptime directives, as the time module does.
 *
 * Supported: %Y %y %m %d %H %I %M %S %f %j %p %b %B %a %A %z %Z %%; any
 * other directive is refused. Names and AM/PM are case-insensitive, whitespace in the
 * format matches one or more white-space characters, and a numeric field
 * takes the most digits that keep the rest of the text matching. Missing
 * fields default to 1900-01-01 00:00:00; tm_wday and tm_yday are computed
 * and tm_isdst is -1 (1 or 0 with %Z naming the local zone).
 *
 * @param text  Text to parse.
 * @param fmt   Format.
 * @param out   Receives the fields.
 * @param us    Receives the %f microseconds; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "time data '...' does not match format '...'",
 *            "unconverted data remains: ...", or "'%q' is a bad directive in
 *            format '...'".
 */

int sp_time_strptime(const char *text, const char *fmt, struct tm *out, int *us)
{
	struct ptime pt;

	if (ptime_parse(text, fmt, &pt) < 0)
		return -1;

	ptime_to_tm(&pt, out);

	if (us)
		*us = pt.us;

	return 0;
}

/**
 * @brief Parses a date-time with strptime directives.
 *
 * Same directives as sp_time_strptime(); a %z in the text makes the value
 * aware.
 *
 * @param text  Text to parse.
 * @param fmt   Format.
 * @param out   Receives the value.
 * @return 0, or -1 with a pending error.
 * @exception ValueError as sp_time_strptime().
 */

int sp_datetime_strptime(const char *text, const char *fmt, struct sp_datetime *out)
{
	struct ptime pt;

	if (ptime_parse(text, fmt, &pt) < 0)
		return -1;

	if (sp_datetime_make(pt.year, pt.month, pt.day, pt.hour, pt.minute,
			     pt.second > 59 ? 59 : pt.second, pt.us, pt.has_gmtoff,
			     (int32_t)pt.gmtoff, out) < 0)
		return -1;

	if (pt.has_gmtoff && pt.zone)
		out->tzname = pt.zone;

	return 0;
}

/**
 * @brief Adds a duration to a date-time.
 *
 * @param dt       Value.
 * @param seconds  Duration, negative to go back; rounded to the microsecond.
 * @param out      Receives the result, with the offset of dt.
 * @return 0, or -1 with a pending error.
 * @exception OverflowError "date value out of range".
 */

int sp_datetime_add(const struct sp_datetime *dt, double seconds, struct sp_datetime *out)
{
	double delta = nearbyint(seconds * 1e6);
	int64_t wall;

	if (isnan(delta) || fabs(delta) > 1e18)
		return SP_RAISE_INT(&OverflowError, "date value out of range");

	*out = *dt;
	out->us += (int64_t)delta;
	wall = out->aware ? out->us + (int64_t)out->offset * US_PER_SEC : out->us;

	if (!wall_in_range(wall))
		return SP_RAISE_INT(&OverflowError, "date value out of range");

	return 0;
}

/**
 * @brief Duration from b to a, in seconds: a - b.
 *
 * @param a  Later value.
 * @param b  Earlier value.
 * @return The difference; 0 with a pending error (test sp_err()).
 * @exception TypeError "can't subtract offset-naive and offset-aware datetimes".
 */

double sp_datetime_diff(const struct sp_datetime *a, const struct sp_datetime *b)
{
	if (a->aware != b->aware) {
		sp_raise(&TypeError, "can't subtract offset-naive and offset-aware datetimes");

		return 0;
	}

	return (double)(a->us - b->us) / 1e6;
}

/**
 * @brief Orders two date-times by the instant they denote.
 *
 * @param a  First value.
 * @param b  Second value.
 * @return Negative, zero or positive; 0 with a pending error (test sp_err()).
 * @exception TypeError "can't compare offset-naive and offset-aware datetimes".
 */

int sp_datetime_cmp(const struct sp_datetime *a, const struct sp_datetime *b)
{
	if (a->aware != b->aware) {
		sp_raise(&TypeError, "can't compare offset-naive and offset-aware datetimes");

		return 0;
	}

	return (a->us > b->us) - (a->us < b->us);
}
