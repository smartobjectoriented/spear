/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Client of the Anthropic Messages API, and the discovery of its credentials.
 *
 * One message, whole or streamed with the final message accumulated from the
 * events, behind authentication, default headers, timeouts and the retry
 * policy of the OpenAI-compatible client. Credentials come from the caller,
 * the environment or a profile written by `ant auth login`, whose signed-in
 * session is refreshed and written back when it expires.
 */

#include <client/models/anthropic_client.h>

#include <sys/stat.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_http.h>
#include <common/sp_log.h>
#include <common/sp_time.h>

SP_EXC_DEFINE(anthropic_AnthropicError, Exception);
SP_EXC_DEFINE(anthropic_APIError, anthropic_AnthropicError);
SP_EXC_DEFINE(anthropic_APIResponseValidationError, anthropic_APIError);
SP_EXC_DEFINE(anthropic_APIStatusError, anthropic_APIError);
SP_EXC_DEFINE(anthropic_APIConnectionError, anthropic_APIError);
SP_EXC_DEFINE(anthropic_APITimeoutError, anthropic_APIConnectionError);
SP_EXC_DEFINE(anthropic_BadRequestError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_AuthenticationError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_PermissionDeniedError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_NotFoundError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_ConflictError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_RequestTooLargeError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_UnprocessableEntityError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_RateLimitError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_OverloadedError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_InternalServerError, anthropic_APIStatusError);
SP_EXC_DEFINE(anthropic_WorkloadIdentityError, anthropic_AnthropicError);

#define TOKEN_ENDPOINT "/v1/oauth/token"
#define TOKEN_EXCHANGE_TIMEOUT 30.0
#define ADVISORY_REFRESH_SECONDS 120
#define MANDATORY_REFRESH_SECONDS 30
#define MAX_ERROR_BODY_CHARS 256
#define CREDENTIALS_FILE_TYPE "oauth_token"
#define CREDENTIALS_FILE_VERSION "1.0"
#define AUTH_TYPE_OIDC_FEDERATION "oidc_federation"
#define AUTH_TYPE_USER_OAUTH "user_oauth"

/** @brief Where a set of credentials gets its tokens. */

enum credentials_kind {
	CREDENTIALS_STATIC,  /**< A fixed token. */
	CREDENTIALS_PROFILE, /**< A profile on disk. */
};

/**
 * @brief A resolved way of obtaining bearer tokens, and the token cache
 *        of the client that uses it.
 */

struct anthropic_credentials {
	enum credentials_kind kind;
	const char *token;            /**< CREDENTIALS_STATIC: the token. */
	const char *profile;          /**< CREDENTIALS_PROFILE: its name. */
	const char *config_path;      /**< configs/<profile>.json. */
	const char *bound_base_url;   /**< The owning client's URL, or NULL. */
	sp_val *config;               /**< Parsed config, once loaded. */
	const char *credentials_path; /**< Set when the config is loaded. */
	const char *base_url;         /**< Host of token exchanges. */
	struct anthropic_access_token *cached; /**< The client's cached token. */
	bool next_force;              /**< Force the next mint (after a 401). */
};

/**
 * @brief The logger of this client.
 *
 * @return The logger.
 */

static struct sp_logger *logger(void)
{
	return sp_log_get("anthropic");
}

/**
 * @brief The name a value's type is printed with.
 *
 * @param v  The value.
 * @return E.g. "dict", "list", "str", "NoneType".
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	case SPV_PTR:
		break;
	}

	return "object";
}

/**
 * @brief Reads an environment variable, an empty value counting as unset.
 *
 * @param name  The variable.
 * @return Its value, or NULL.
 */

static const char *env_nonempty(const char *name)
{
	const char *value = sp_env_get(name, NULL);

	return sp_empty(value) ? NULL : value;
}

/**
 * @brief The configuration directory of the profiles.
 *
 * @return ANTHROPIC_CONFIG_DIR, else ~/.config/anthropic.
 */

static char *config_dir(void)
{
	const char *env = env_nonempty("ANTHROPIC_CONFIG_DIR");

	if (env)
		return sp_strdup(env);

	return sp_path_join(sp_path_home(), ".config", "anthropic", NULL);
}

/**
 * @brief The stripped content of <config dir>/active_config.
 *
 * @return The profile it names, or NULL when the file is absent or empty.
 */

static char *read_active_config_pointer(void)
{
	char *text = sp_fs_read_text(sp_path_join(config_dir(), "active_config", NULL));

	if (!text) {
		if (sp_err_is(&OSError))
			sp_err_clear();

		return NULL;
	}

	text = sp_strip(text);

	return *text ? text : NULL;
}

/**
 * @brief Rejects profile names that could escape the config directory.
 *
 * @param profile  The name.
 * @param source   Where the name came from, for the message.
 * @return 0, or -1 with a pending anthropic_AnthropicError.
 */

static int validate_profile_name(const char *profile, const char *source)
{
	if (sp_empty(profile))
		return SP_RAISE_INT(&anthropic_AnthropicError, "%s must not be empty.", source);

	if (!sp_streq(profile, sp_strip(profile)))
		return SP_RAISE_INT(&anthropic_AnthropicError,
				    "%s %s has leading or trailing whitespace.", source,
				    sp_repr(profile));

	if (profile[0] == '.')
		return SP_RAISE_INT(&anthropic_AnthropicError, "%s %s must not start with a dot.",
				    source, sp_repr(profile));

	if (strchr(profile, '/') || strchr(profile, '\\'))
		return SP_RAISE_INT(&anthropic_AnthropicError,
				    "%s %s must not contain path separators — profiles are "
				    "filenames under the config directory. Pick a name without %s.",
				    source, sp_repr(profile), sp_repr(strchr(profile, '/') ? "/" : "\\"));

	return 0;
}

/**
 * @brief The active profile: ANTHROPIC_PROFILE, the pointer file, or "default".
 *
 * @return The name; NULL with a pending error when it is unsafe.
 */

static const char *active_profile(void)
{
	const char *env = env_nonempty("ANTHROPIC_PROFILE");
	char *name;

	if (env)
		return validate_profile_name(env, "ANTHROPIC_PROFILE") < 0 ? NULL : env;

	name = read_active_config_pointer();

	if (!name)
		return "default";

	return validate_profile_name(name, "active_config pointer file") < 0 ? NULL : name;
}

/**
 * @brief A file of a profile, checked to stay under the config directory.
 *
 * @param profile  The profile.
 * @param subdir   "configs" or "credentials".
 * @return <config dir>/<subdir>/<profile>.json; NULL with a pending error.
 */

static char *profile_file_path(const char *profile, const char *subdir)
{
	char *base, *candidate, *base_resolved, *candidate_resolved;

	if (validate_profile_name(profile, "profile name") < 0)
		return NULL;

	base = config_dir();
	candidate = sp_path_join(base, subdir, sp_cat(profile, ".json", NULL), NULL);
	base_resolved = sp_path_resolve(base, false);
	candidate_resolved = sp_path_resolve(candidate, false);

	if (!base_resolved || !candidate_resolved)
		return NULL;

	if (!sp_path_is_relative_to(candidate_resolved, base_resolved))
		return static_cast<char*>(sp_raise(&anthropic_AnthropicError,
				"Resolved path %s escapes config directory %s.", candidate_resolved,
				base_resolved));

	return candidate;
}

/**
 * @brief Whether the active profile's config file exists.
 *
 * @return false also when the profile name is unsafe.
 */

static bool has_active_profile_config(void)
{
	const char *profile = active_profile();
	char *path = profile ? profile_file_path(profile, "configs") : NULL;

	if (!path) {
		if (sp_err_is(&OSError) || sp_err_is(&anthropic_AnthropicError))
			sp_err_clear();

		return false;
	}

	return sp_fs_is_file(path);
}

/**
 * @brief Rejects a token-exchange URL that is not https or loopback http.
 *
 * @param url    The URL.
 * @param field  What it is, for the message.
 * @return 0, or -1 with a pending anthropic_AnthropicError.
 */

static int require_https(const char *url, const char *field)
{
	char *lowered = sp_rstrip_chars(sp_lower(url), "/");

	if (sp_startswith(lowered, "https://") || sp_startswith(lowered, "http://localhost") ||
	    sp_startswith(lowered, "http://127.0.0.1") || sp_startswith(lowered, "http://[::1]"))
		return 0;

	return SP_RAISE_INT(&anthropic_AnthropicError,
			    "%s must use https (got %s); the token-exchange endpoint carries "
			    "secret material and cannot be used over cleartext HTTP.",
			    field, sp_repr(url));
}

/**
 * @brief Credentials that always return the same token.
 *
 * @param token  The token.
 * @return The credentials.
 */

static struct anthropic_credentials *static_credentials(const char *token)
{
	struct anthropic_credentials *self = SP_NEW(struct anthropic_credentials);

	self->kind = CREDENTIALS_STATIC;
	self->token = token;

	return self;
}

/**
 * @brief Credentials of a profile on disk; nothing is read yet.
 *
 * @param profile  The profile, or NULL for the active one.
 * @return The credentials; NULL with a pending error for an unsafe name.
 */

static struct anthropic_credentials *profile_credentials(const char *profile)
{
	struct anthropic_credentials *self = SP_NEW(struct anthropic_credentials);

	self->kind = CREDENTIALS_PROFILE;
	self->profile = profile ? profile : active_profile();

	if (!self->profile)
		return NULL;

	self->config_path = profile_file_path(self->profile, "configs");

	if (!self->config_path)
		return NULL;

	self->base_url = ANTHROPIC_CLIENT_DEFAULT_BASE_URL;

	return self;
}

/**
 * @brief The token-exchange host: the profile's, the bound one, or the default.
 *
 * @param self    The credentials.
 * @param config  The parsed config.
 * @return The URL without a trailing slash.
 */

static const char *resolve_base_url(const struct anthropic_credentials *self,
				    const sp_val *config)
{
	if (spv_truthy(spv_get(config, "base_url")))
		return sp_rstrip_chars(spv_to_str(spv_get(config, "base_url")), "/");

	if (self->bound_base_url)
		return self->bound_base_url;

	return ANTHROPIC_CLIENT_DEFAULT_BASE_URL;
}

/**
 * @brief Fills empty profile fields from the matching environment variables.
 *
 * @param config  The config dict.
 * @param auth    Its authentication dict.
 */

static void fill_missing_from_env(sp_val *config, sp_val *auth)
{
	static const char *const pairs[][2] = {
		{ "base_url", "ANTHROPIC_BASE_URL" },
		{ "organization_id", "ANTHROPIC_ORGANIZATION_ID" },
		{ "workspace_id", "ANTHROPIC_WORKSPACE_ID" },
	};
	const char *value;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(pairs); i++) {
		value = env_nonempty(pairs[i][1]);

		if (!spv_truthy(spv_get(config, pairs[i][0])) && value)
			spv_set_str(config, pairs[i][0], value);
	}

	value = env_nonempty("ANTHROPIC_SCOPE");

	if (!spv_truthy(spv_get(auth, "scope")) && value)
		spv_set_str(auth, "scope", value);
}

/**
 * @brief Reads and caches the profile's config file.
 *
 * @param self  The credentials.
 * @return The config; NULL with a pending anthropic_AnthropicError.
 */

static sp_val *load_config(struct anthropic_credentials *self)
{
	sp_val *config, *auth;
	const char *override;
	char *raw, *message;

	if (self->config)
		return self->config;

	raw = sp_fs_read_text(self->config_path);

	if (!raw) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
					"Config file not found at %s (profile %s). Set "
					"ANTHROPIC_PROFILE to select a different profile, or set "
					"ANTHROPIC_CONFIG_DIR to relocate the config directory.",
					self->config_path, sp_repr(self->profile)));
		}

		if (sp_err_is(&OSError) || sp_err_is(&UnicodeDecodeError)) {
			message = sp_strdup(sp_err_msg());
			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
					"Config file at %s could not be read: %s", self->config_path,
					message));
		}

		return NULL;
	}

	config = sp_json_loads(raw);

	if (!config && sp_err()) {
		message = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError, "Config file at %s is not valid JSON: %s",
				self->config_path, message));
	}

	if (!spv_is_dict(config))
		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"Config file at %s must contain a JSON object, not %s.",
				self->config_path, type_name(config)));

	auth = spv_get(config, "authentication");

	if (!spv_is_dict(auth))
		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"Config file at %s is missing the 'authentication' object. Expected "
				"shape: {\"authentication\": {\"type\": \"%s\"|\"%s\", ...}, ...}",
				self->config_path, AUTH_TYPE_OIDC_FEDERATION, AUTH_TYPE_USER_OAUTH));

	fill_missing_from_env(config, auth);
	self->base_url = resolve_base_url(self, config);

	if (require_https(self->base_url, sp_cat(self->config_path, ": base_url", NULL)) < 0)
		return NULL;

	override = spv_truthy(spv_get(auth, "credentials_path"))
			   ? spv_to_str(spv_get(auth, "credentials_path"))
			   : NULL;
	self->credentials_path = override ? sp_path_expanduser(override)
					  : profile_file_path(self->profile, "credentials");

	if (!self->credentials_path)
		return NULL;

	self->config = config;

	return config;
}

/**
 * @brief Adopts the owning client's URL as the fallback token-exchange host.
 *
 * @param self      The credentials.
 * @param base_url  The client's base URL.
 * @return 0, or -1 with a pending anthropic_AnthropicError.
 */

static int bind_base_url(struct anthropic_credentials *self, const char *base_url)
{
	char *bound;

	if (self->kind != CREDENTIALS_PROFILE)
		return 0;

	bound = sp_rstrip_chars(base_url, "/");

	if (require_https(bound, sp_cat(self->config_path, ": base_url", NULL)) < 0)
		return -1;

	self->bound_base_url = bound;

	if (self->config) {
		self->base_url = resolve_base_url(self, self->config);

		return require_https(self->base_url, sp_cat(self->config_path, ": base_url", NULL));
	}

	return 0;
}

/**
 * @brief Headers the profile wants on every request.
 *
 * @param self  The credentials.
 * @return A dict of str, e.g. {"anthropic-workspace-id": ...}; empty for
 *         credentials that come from no profile.
 */

sp_val *anthropic_credentials_extra_headers(const struct anthropic_credentials *self)
{
	struct anthropic_credentials *mutable_self = (struct anthropic_credentials *)self;
	sp_val *headers = spv_dict(), *config, *workspace_id;

	if (self->kind != CREDENTIALS_PROFILE)
		return headers;

	config = load_config(mutable_self);

	if (!config)
		return NULL;

	/*
	 * A federated token is already workspace-scoped; only other profiles
	 * name the workspace in a header.
	 */

	workspace_id = spv_get(config, "workspace_id");

	if (!sp_streq(spv_get_str(spv_get(config, "authentication"), "type"),
		      AUTH_TYPE_OIDC_FEDERATION) &&
	    spv_truthy(workspace_id))
		spv_set_str(headers, "anthropic-workspace-id", spv_to_str(workspace_id));

	return headers;
}

/**
 * @brief The API host the profile is configured for.
 *
 * @param self  The credentials.
 * @return The URL without a trailing "/", or NULL when the profile names none.
 */

const char *anthropic_credentials_base_url(const struct anthropic_credentials *self)
{
	sp_val *config;

	if (self->kind != CREDENTIALS_PROFILE)
		return NULL;

	config = load_config((struct anthropic_credentials *)self);

	if (!config) {
		sp_err_clear();

		return NULL;
	}

	if (!spv_truthy(spv_get(config, "base_url")))
		return NULL;

	return sp_rstrip_chars(spv_to_str(spv_get(config, "base_url")), "/");
}

/**
 * @brief Runs steps 2 to 4 of the resolution described at the top of this file.
 *
 * Selecting a credential is not holding one: a profile left behind by a
 * sign-out still resolves here. anthropic_credentials_token() settles it.
 *
 * @param base_url  Where token exchanges go unless the profile names its own
 *                  host; NULL for the default URL.
 * @return The credentials. NULL without a pending error when nothing
 *         matches, and also when ANTHROPIC_API_KEY is set, since an API key
 *         is not a bearer token; NULL with a pending error when an
 *         explicitly selected profile is broken.
 * @exception anthropic_AnthropicError for a missing, unreadable or malformed
 *            selected profile, an unsafe profile name, or a base URL that is
 *            neither https nor a loopback http address.
 */

struct anthropic_credentials *anthropic_client_default_credentials(const char *base_url)
{
	struct anthropic_credentials *creds;
	const char *auth_token;
	char *pointer;

	if (!base_url)
		base_url = ANTHROPIC_CLIENT_DEFAULT_BASE_URL;

	/* An API key is not a bearer token: the client sends it itself. */

	if (env_nonempty("ANTHROPIC_API_KEY"))
		return NULL;

	auth_token = env_nonempty("ANTHROPIC_AUTH_TOKEN");

	if (auth_token)
		return static_credentials(auth_token);

	/*
	 * A profile the user explicitly selected surfaces its errors; one
	 * merely found on disk is skipped when broken.
	 */

	pointer = read_active_config_pointer();

	if (env_nonempty("ANTHROPIC_PROFILE") || env_nonempty("ANTHROPIC_CONFIG_DIR") || pointer) {
		creds = profile_credentials(NULL);

		if (!creds || bind_base_url(creds, base_url) < 0 ||
		    !anthropic_credentials_extra_headers(creds))
			return NULL;

		return creds;
	}

	if (has_active_profile_config()) {
		creds = profile_credentials(NULL);

		if (!creds || bind_base_url(creds, base_url) < 0)
			return NULL;

		if (!anthropic_credentials_extra_headers(creds)) {
			if (sp_err_is(&anthropic_AnthropicError))
				sp_err_clear();

			return NULL;
		}

		return creds;
	}

	return NULL;
}

/**
 * @brief Reads an expiry as whole Unix seconds.
 *
 * @param value   The stored value, or NULL.
 * @param source  The file it comes from.
 * @param out     Receives a fresh int value, or NULL for no expiry.
 * @return 0, or -1 with a pending anthropic_AnthropicError.
 */

static int coerce_expires_at(const sp_val *value, const char *source, sp_val **out)
{
	int64_t number;

	*out = NULL;

	if (!value || spv_is_none(value))
		return 0;

	if (spv_is_int(value) || spv_is_bool(value)) {
		*out = spv_int(spv_as_int(value, 0));

		return 0;
	}

	if (spv_is_float(value)) {
		*out = spv_int((int64_t)value->u.f);

		return 0;
	}

	if (spv_is_str(value) && sp_parse_int(value->u.s, &number)) {
		*out = spv_int(number);

		return 0;
	}

	return SP_RAISE_INT(&anthropic_AnthropicError,
			    "credentials file at %s has invalid 'expires_at' %s; expected an "
			    "integer Unix timestamp in seconds. The SDK does not parse ISO8601 — "
			    "convert with int(datetime.timestamp()) before writing the file.",
			    source, spv_repr(value));
}

/**
 * @brief Reads the credentials file, refusing one open to other users.
 *
 * @param self  The credentials, config loaded.
 * @return The dict; NULL with a pending anthropic_AnthropicError.
 */

static sp_val *read_credentials(struct anthropic_credentials *self)
{
	const char *path = self->credentials_path;
	struct sp_stat st;
	sp_val *creds, *actual;
	char *text, *message;
	unsigned mode;

	if (sp_fs_lstat(path, &st) < 0) {
		message = sp_strdup(sp_err_msg());

		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
					"Credentials file not found at %s (profile %s).", path,
					sp_repr(self->profile)));
		}

		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"Credentials file at %s could not be accessed: %s", path, message));
	}

	if (S_ISLNK(st.mode))
		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"Credentials file at %s is a symlink; refusing to follow (move the "
				"real file into place to keep secret material on the expected "
				"filesystem).", path));

	mode = st.mode & 07777;

	if (mode & 0004)
		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"Credentials file at %s is world-readable (mode %#o); run `chmod "
				"600 %s` before retrying.", path, mode, path));

	if (mode & 0070)
		sp_logger_warning(logger(),
				  "Credentials file at %s is group-readable (mode %#o); consider "
				  "`chmod 600 %s`.", path, mode, path);

	text = sp_fs_read_text(path);

	if (!text) {
		message = sp_strdup(sp_err_msg());

		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
					"Credentials file not found at %s (profile %s).", path,
					sp_repr(self->profile)));
		}

		if (!sp_err_is(&OSError) && !sp_err_is(&UnicodeDecodeError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"Credentials file at %s could not be read: %s", path, message));
	}

	creds = sp_json_loads(text);

	if (!creds && sp_err()) {
		message = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"Credentials file at %s is not valid JSON: %s", path, message));
	}

	if (!spv_is_dict(creds))
		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"Credentials file at %s must contain a JSON object, not %s.", path,
				type_name(creds)));

	actual = spv_get(creds, "type");

	if (actual && !spv_is_none(actual) && !sp_streq(spv_as_str(actual), CREDENTIALS_FILE_TYPE))
		return static_cast<sp_val*>(sp_raise(&anthropic_AnthropicError,
				"credentials file has type %s; expected %s for authentication.type "
				"%s",
				spv_repr(actual), sp_repr(CREDENTIALS_FILE_TYPE),
				spv_repr(spv_get(spv_get(self->config, "authentication"), "type"))));

	return creds;
}

/**
 * @brief Replaces the credentials file, atomically and durably, mode 0600.
 *
 * @param self  The credentials.
 * @param data  The new content.
 * @return 0, or -1 with a pending OSError.
 */

static int write_credentials(struct anthropic_credentials *self, const sp_val *data)
{
	struct sp_atomic_opts opts = { 0 };
	char *parent = sp_path_dirname(self->credentials_path);

	if (sp_fs_mkdir(parent, 0700, true, true) < 0)
		return -1;

	opts.prefix = sp_fmt(".%s.", sp_path_basename(self->credentials_path));
	opts.suffix = ".tmp";
	opts.mode = 0600;
	opts.sync_dir = true;

	return sp_fs_write_text_atomic(self->credentials_path, sp_json_dumps_ex(data, 0, 2),
				       &opts);
}

/**
 * @brief Shortens a token-endpoint error body before it goes into a message.
 *
 * @param body  The decoded body, its text, or NULL.
 * @return The redacted body: the OAuth error fields of a dict, a string cut
 *         at 256 characters, or None.
 */

static sp_val *redact_body(const sp_val *body)
{
	static const char *const keys[] = { "error", "error_description", "error_uri" };
	sp_val *kept;
	size_t i, n;

	if (spv_is_str(body)) {
		n = sp_cplen(body->u.s);

		if (n <= MAX_ERROR_BODY_CHARS)
			return spv_str(body->u.s);

		return spv_str(sp_fmt("%s... <%zu more chars>",
				      sp_cpslice(body->u.s, 0, MAX_ERROR_BODY_CHARS),
				      n - MAX_ERROR_BODY_CHARS));
	}

	if (spv_is_dict(body)) {
		kept = spv_dict();

		for (i = 0; i < SP_ARRAY_LEN(keys); i++) {
			if (spv_has(body, keys[i]))
				spv_set(kept, keys[i], spv_get(body, keys[i]));
		}

		return kept;
	}

	return NULL;
}

/**
 * @brief Raises a token-exchange error, request id appended to the message.
 *
 * @param message     The message.
 * @param status      The HTTP status, or 0 for none.
 * @param body        The redacted body, or NULL.
 * @param request_id  The request id, or NULL.
 * @return NULL, with anthropic_WorkloadIdentityError pending.
 */

static void *raise_workload_error(const char *message, int status, sp_val *body,
				  const char *request_id)
{
	sp_val *payload = spv_dict_of("status_code", status ? spv_int(status) : NULL,
				      "body", body,
				      "request_id", request_id ? spv_str(request_id) : NULL, NULL);

	if (request_id)
		message = sp_fmt("%s [request_id=%s]", message, request_id);

	return sp_raise_with(&anthropic_WorkloadIdentityError, payload, "%s", message);
}

/**
 * @brief Refreshes a signed-in session at the token endpoint.
 *
 * @param self           The credentials, config loaded.
 * @param creds          The current credentials dict, updated and written back.
 * @param refresh_token  The refresh token.
 * @param client_id      The OAuth client id.
 * @return The new token; NULL with a pending error.
 */

static struct anthropic_access_token *refresh_user_oauth(struct anthropic_credentials *self,
							 sp_val *creds, const char *refresh_token,
							 const char *client_id)
{
	struct anthropic_access_token *token;
	struct sp_http_req *req;
	struct sp_http_resp *resp;
	sp_val *payload, *raw_expires_in, *redacted;
	const char *request_id, *new_access, *new_refresh;
	char *body, *message;
	int64_t expires_in, expires_at;

	body = sp_json_dumps(spv_dict_of("grant_type", spv_str("refresh_token"),
					 "refresh_token", spv_str(refresh_token),
					 "client_id", spv_str(client_id), NULL));
	req = sp_http_req_new("POST", sp_cat(self->base_url, TOKEN_ENDPOINT, NULL));
	sp_http_req_header(req, "Content-Type", "application/json");

	/* Only the OAuth flag: the federation one would misroute this grant. */

	sp_http_req_header(req, "anthropic-beta", ANTHROPIC_CLIENT_OAUTH_BETA);
	sp_http_req_header(req, "User-Agent", OPENAI_CLIENT_USER_AGENT);
	req->body = body;
	req->body_len = strlen(body);
	req->timeout = TOKEN_EXCHANGE_TIMEOUT;

	resp = sp_http_request(req);

	if (!resp) {
		if (!sp_err_is(&HTTPError))
			return NULL;

		message = sp_fmt("user_oauth refresh failed to reach token endpoint: %s",
				 sp_err_msg());
		sp_err_clear();

		return static_cast<struct anthropic_access_token*>(raise_workload_error(message, 0, NULL, NULL));
	}

	request_id = sp_http_resp_header(resp, "request-id");
	payload = sp_json_loads(resp->body);

	if (!payload && sp_err())
		sp_err_clear();

	if (resp->status != 200) {
		redacted = redact_body(payload ? payload : spv_str(resp->body));

		return static_cast<struct anthropic_access_token*>(raise_workload_error(sp_fmt("user_oauth refresh failed (HTTP %d): %s",
						   resp->status, spv_to_str(redacted)),
					    resp->status, redacted, request_id));
	}

	if (!payload && !sp_streq(sp_strip(resp->body), "null"))
		return static_cast<struct anthropic_access_token*>(raise_workload_error(
			sp_fmt("user_oauth refresh returned a non-JSON response (status %d).",
			       resp->status),
			resp->status, NULL, request_id));

	if (!spv_is_dict(payload))
		return static_cast<struct anthropic_access_token*>(raise_workload_error(
			sp_fmt("user_oauth refresh returned a JSON %s (status %d); expected an "
			       "object.", type_name(payload), resp->status),
			resp->status, NULL, request_id));

	if (!spv_truthy(spv_get(payload, "access_token")))
		return static_cast<struct anthropic_access_token*>(raise_workload_error("user_oauth refresh response missing 'access_token'", 0,
					    NULL, NULL));

	new_access = spv_to_str(spv_get(payload, "access_token"));
	raw_expires_in = spv_has(payload, "expires_in") ? spv_get(payload, "expires_in")
							: spv_int(3600);

	if (spv_is_int(raw_expires_in) || spv_is_bool(raw_expires_in))
		expires_in = spv_as_int(raw_expires_in, 0);
	else if (spv_is_float(raw_expires_in))
		expires_in = (int64_t)raw_expires_in->u.f;
	else if (!spv_is_str(raw_expires_in) || !sp_parse_int(raw_expires_in->u.s, &expires_in))
		return static_cast<struct anthropic_access_token*>(raise_workload_error(
			sp_fmt("user_oauth refresh response has invalid 'expires_in' %s; expected "
			       "an integer number of seconds.", spv_repr(raw_expires_in)),
			0, NULL, NULL));

	expires_at = (int64_t)sp_time_now() + expires_in;
	new_refresh = spv_truthy(spv_get(payload, "refresh_token"))
			      ? spv_to_str(spv_get(payload, "refresh_token"))
			      : refresh_token;

	spv_set_str(creds, "version", CREDENTIALS_FILE_VERSION);
	spv_set_str(creds, "type", CREDENTIALS_FILE_TYPE);
	spv_set_str(creds, "access_token", new_access);
	spv_set_int(creds, "expires_at", expires_at);
	spv_set_str(creds, "refresh_token", new_refresh);

	/* The refresh token may have rotated: losing it would sign the user out. */

	if (write_credentials(self, creds) < 0)
		return NULL;

	token = SP_NEW(struct anthropic_access_token);
	token->token = new_access;
	token->expires_at = spv_int(expires_at);

	return token;
}

/**
 * @brief The token of a signed-in session, refreshed when it has expired.
 *
 * Without a client id the file is rotated by someone else and read as it is.
 *
 * @param self           The credentials, config loaded.
 * @param auth           The authentication dict.
 * @param force_refresh  Refresh even a token that looks fresh.
 * @return The token; NULL with a pending error.
 */

static struct anthropic_access_token *call_user_oauth(struct anthropic_credentials *self,
						      const sp_val *auth, bool force_refresh)
{
	struct anthropic_access_token *token = SP_NEW(struct anthropic_access_token);
	sp_val *creds = read_credentials(self), *expires_at;
	const char *client_id;

	if (!creds)
		return NULL;

	if (!spv_truthy(spv_get(creds, "access_token")))
		return static_cast<struct anthropic_access_token*>(sp_raise(&anthropic_AnthropicError,
				"Credentials file at %s is missing 'access_token'.",
				self->credentials_path));

	token->token = spv_to_str(spv_get(creds, "access_token"));
	client_id = spv_truthy(spv_get(auth, "client_id")) ? spv_to_str(spv_get(auth, "client_id"))
							   : NULL;

	if (!client_id) {
		if (coerce_expires_at(spv_get(creds, "expires_at"), self->credentials_path,
				      &token->expires_at) < 0)
			return NULL;

		return token;
	}

	if (!spv_truthy(spv_get(creds, "refresh_token")))
		return static_cast<struct anthropic_access_token*>(raise_workload_error(
			sp_fmt("credentials file for profile %s (authentication.type %s with "
			       "client_id) must include 'refresh_token': %s",
			       sp_repr(self->profile), sp_repr(AUTH_TYPE_USER_OAUTH),
			       self->credentials_path),
			0, NULL, NULL));

	/*
	 * Strict expiry only: the client's cache owns the early-refresh policy.
	 * A forced call (after a 401) never re-serves the stored token.
	 */

	if (coerce_expires_at(spv_get(creds, "expires_at"), self->credentials_path,
			      &expires_at) < 0)
		return NULL;

	if (!force_refresh && expires_at && sp_time_now() < (double)expires_at->u.i) {
		token->expires_at = expires_at;

		return token;
	}

	return refresh_user_oauth(self, creds, spv_to_str(spv_get(creds, "refresh_token")),
				  client_id);
}

/**
 * @brief Returns a valid token, minting or refreshing one when needed.
 *
 * A fixed token is returned as it is. A signed-in session returns the stored
 * token while it is fresh, else refreshes it at the provider and rewrites the
 * credentials file atomically. A profile of another authentication type is
 * refused.
 *
 * @param self           The credentials.
 * @param force_refresh  Ignore any stored token that still looks fresh.
 * @return The token; NULL with a pending error when there is nothing to
 *         mint from or the exchange fails.
 * @exception anthropic_AnthropicError for a missing, unreadable, malformed or
 *            world-readable credentials file, or an unsupported profile type.
 * @exception anthropic_WorkloadIdentityError when the provider refuses the
 *            exchange or cannot be reached.
 */

struct anthropic_access_token *anthropic_credentials_token(struct anthropic_credentials *self,
							    bool force_refresh)
{
	struct anthropic_access_token *token;
	sp_val *config;
	const char *auth_type;

	if (self->kind == CREDENTIALS_STATIC) {
		token = SP_NEW(struct anthropic_access_token);
		token->token = self->token;

		return token;
	}

	config = load_config(self);

	if (!config)
		return NULL;

	auth_type = spv_get_str(spv_get(config, "authentication"), "type");

	if (sp_streq(auth_type, AUTH_TYPE_USER_OAUTH))
		return call_user_oauth(self, spv_get(config, "authentication"), force_refresh);

	if (sp_streq(auth_type, AUTH_TYPE_OIDC_FEDERATION))
		return static_cast<struct anthropic_access_token*>(sp_raise(&anthropic_AnthropicError,
				"Profile %s at %s uses authentication.type %s, which this client "
				"does not support; set ANTHROPIC_API_KEY or ANTHROPIC_AUTH_TOKEN "
				"instead.",
				sp_repr(self->profile), self->config_path,
				sp_repr(AUTH_TYPE_OIDC_FEDERATION)));

	return static_cast<struct anthropic_access_token*>(sp_raise(&anthropic_AnthropicError,
			"Unknown authentication.type %s at %s. Expected %s or %s.",
			spv_repr(spv_get(spv_get(config, "authentication"), "type")),
			self->config_path, sp_repr(AUTH_TYPE_OIDC_FEDERATION),
			sp_repr(AUTH_TYPE_USER_OAUTH)));
}

/**
 * @brief Mints a token, retrying once forced when the endpoint says 401.
 *
 * @param self  The credentials.
 * @return The token; NULL with a pending error.
 */

static struct anthropic_access_token *call_provider(struct anthropic_credentials *self)
{
	bool force = self->next_force;
	struct anthropic_access_token *token = anthropic_credentials_token(self, force);

	if (!token && sp_err_is(&anthropic_WorkloadIdentityError) &&
	    spv_get_int(sp_err_payload(), "status_code", 0) == 401) {
		sp_err_clear();
		token = anthropic_credentials_token(self, true);
	}

	if (token)
		self->next_force = false;

	return token;
}

/**
 * @brief The bearer token of the next request, from the cache when fresh.
 *
 * Far from expiry the cached token is used; close to it a refresh is tried
 * and the cached token kept if it fails; past the mandatory threshold a
 * refresh must succeed.
 *
 * @param self  The credentials.
 * @return The token text; NULL with a pending error.
 */

static const char *cached_token(struct anthropic_credentials *self)
{
	struct anthropic_access_token *cached = self->cached, *fresh;
	double remaining;

	if (cached) {
		if (!cached->expires_at)
			return cached->token;

		remaining = (double)cached->expires_at->u.i - sp_time_now();

		if (remaining > ADVISORY_REFRESH_SECONDS)
			return cached->token;

		if (remaining > MANDATORY_REFRESH_SECONDS) {
			fresh = call_provider(self);

			if (!fresh) {
				if (!sp_err_is(&Exception))
					return NULL;

				sp_logger_warning(logger(), "Advisory token refresh failed: %s",
						  sp_err_msg());
				sp_err_clear();

				return cached->token;
			}

			self->cached = fresh;

			return fresh->token;
		}
	}

	fresh = call_provider(self);

	if (!fresh)
		return NULL;

	self->cached = fresh;

	return fresh->token;
}

/**
 * @brief Drops the cached token so the next request mints a fresh one.
 *
 * @param self  The credentials.
 */

static void invalidate(struct anthropic_credentials *self)
{
	self->cached = NULL;
	self->next_force = true;
}

/**
 * @brief Waits with the real clock.
 *
 * @param ctx      Unused.
 * @param seconds  How long.
 */

static void real_sleep(void *ctx, double seconds)
{
	sp_sleep(seconds);
}

/**
 * @brief A URL with a trailing slash added when missing.
 *
 * @param url  The URL.
 * @return The URL ending with "/".
 */

static char *with_trailing_slash(const char *url)
{
	return sp_endswith(url, "/") ? sp_strdup(url) : sp_cat(url, "/", NULL);
}

static sp_val *http_request(void *self, const char *method, const char *path,
			    const sp_val *params);
static int http_stream(void *self, const char *method, const char *path, const sp_val *params,
		       anthropic_client_event_fn on_event, void *ctx);

static const struct anthropic_client_ops http_ops = { http_request, http_stream };

/**
 * @brief Builds a client that talks HTTP, resolving its credential.
 *
 * With none of api_key, auth_token, credentials and profile set, the whole
 * resolution of this file's first comment runs. Nothing is contacted here: a
 * credential that resolves to nothing only fails at the first request.
 * Every request carries "anthropic-version", "Accept" and "Content-Type:
 * application/json", a User-Agent, the profile's headers, the default
 * headers, and X-Api-Key or a bearer token; a minted token also adds the
 * OAuth beta flag to "anthropic-beta".
 *
 * @param opts  Options; NULL for all defaults.
 * @return The client; NULL with a pending error.
 * @exception TypeError when both credentials and profile are given.
 * @exception anthropic_AnthropicError when the named or explicitly selected
 *            profile is broken.
 */

struct anthropic_client *anthropic_client_new(const struct anthropic_client_opts *opts)
{
	static const struct anthropic_client_opts defaults = {};
	struct anthropic_client *self = SP_NEW(struct anthropic_client);
	struct anthropic_credentials *credentials;
	sp_val *headers = spv_dict(), *credential_headers = NULL;
	const char *base_url, *custom, *profile_url;
	struct sp_strv *lines;
	char *name, *value;
	bool explicit_url;
	size_t i;

	if (!opts)
		opts = &defaults;

	credentials = opts->credentials;
	self->api_key = opts->api_key;
	self->auth_token = opts->auth_token;

	/* Explicit credential arguments are total: the environment is then not read. */

	if (!opts->api_key && !opts->auth_token && !opts->credentials && !opts->profile) {
		self->api_key = env_nonempty("ANTHROPIC_API_KEY");
		self->auth_token = env_nonempty("ANTHROPIC_AUTH_TOKEN");
	}

	base_url = opts->base_url ? opts->base_url : sp_env_get("ANTHROPIC_BASE_URL", NULL);
	explicit_url = base_url != NULL;

	if (!base_url)
		base_url = ANTHROPIC_CLIENT_DEFAULT_BASE_URL;

	custom = sp_env_get("ANTHROPIC_CUSTOM_HEADERS", NULL);

	if (custom) {
		lines = sp_split(custom, "\n");

		for (i = 0; i < lines->len; i++) {
			if (sp_partition(lines->items[i], ":", &name, &value))
				spv_set_str(headers, sp_strip(name), sp_strip(value));
		}
	}

	spv_update(headers, opts->default_headers);

	if (opts->profile) {
		if (credentials)
			return static_cast<struct anthropic_client*>(sp_raise(&TypeError,
					"Pass at most one of `credentials=`, `config=`, or `profile=`."));

		credentials = profile_credentials(opts->profile);

		if (!credentials)
			return NULL;

		credential_headers = anthropic_credentials_extra_headers(credentials);

		if (!credential_headers)
			return NULL;

		profile_url = anthropic_credentials_base_url(credentials);

		if (!explicit_url && profile_url)
			base_url = profile_url;
	}

	if (!credentials && !self->api_key && !self->auth_token) {
		credentials = anthropic_client_default_credentials(base_url);

		if (!credentials && sp_err())
			return NULL;

		if (credentials) {
			credential_headers = anthropic_credentials_extra_headers(credentials);

			if (!credential_headers)
				return NULL;

			profile_url = anthropic_credentials_base_url(credentials);

			if (!explicit_url && profile_url)
				base_url = profile_url;
		}
	}

	if (credentials && bind_base_url(credentials, base_url) < 0)
		return NULL;

	if (credential_headers) {
		spv_update(credential_headers, headers);
		headers = credential_headers;
	}

	self->credentials = credentials;
	self->base_url = with_trailing_slash(base_url);
	self->default_headers = headers;

	if (opts->timeout == 0) {
		self->timeout = ANTHROPIC_CLIENT_DEFAULT_TIMEOUT;
		self->connect_timeout = ANTHROPIC_CLIENT_DEFAULT_CONNECT_TIMEOUT;
	} else {
		self->timeout = opts->timeout;
		self->connect_timeout = opts->timeout;
	}

	if (opts->connect_timeout != 0)
		self->connect_timeout = opts->connect_timeout;

	self->max_retries = opts->max_retries ? spv_as_int(opts->max_retries, 0)
					      : ANTHROPIC_CLIENT_DEFAULT_MAX_RETRIES;
	self->sleep_fn = opts->sleep_fn ? opts->sleep_fn : real_sleep;
	self->sleep_ctx = opts->sleep_fn ? opts->sleep_ctx : NULL;
	self->ops = &http_ops;
	self->self = self;

	return self;
}

/**
 * @brief Builds a client whose exchanges are performed by the caller.
 *
 * @param ops       The two entry points; must outlive the client.
 * @param self      Passed back as their first argument.
 * @param base_url  Reported as the client's base URL; NULL for "".
 * @return The client.
 */

struct anthropic_client *anthropic_client_new_with_ops(const struct anthropic_client_ops *ops,
							void *self, const char *base_url)
{
	struct anthropic_client *client = SP_NEW(struct anthropic_client);

	client->base_url = base_url ? base_url : "";
	client->timeout = ANTHROPIC_CLIENT_DEFAULT_TIMEOUT;
	client->connect_timeout = ANTHROPIC_CLIENT_DEFAULT_CONNECT_TIMEOUT;
	client->max_retries = ANTHROPIC_CLIENT_DEFAULT_MAX_RETRIES;
	client->default_headers = spv_dict();
	client->sleep_fn = real_sleep;
	client->ops = ops;
	client->self = self;

	return client;
}

/**
 * @brief Creates a message and returns it whole.
 *
 * POST <base_url>v1/messages.
 *
 * @param client  The client.
 * @param params  The request.
 * @return The message object: "id", "type", "role", "model", "content" (a
 *         list of blocks), "stop_reason", "stop_sequence", "usage"; NULL with
 *         a pending error.
 * @exception ValueError when params asks for "stream", or when "max_tokens"
 *            is so large that the answer may take longer than ten minutes
 *            and no "timeout" is given: such a request must be streamed.
 * @exception TypeError when no credential could be resolved.
 * @exception anthropic_APIStatusError (or its subtype for the status) on a
 *            4xx or 5xx answer left after the retries.
 * @exception anthropic_APIConnectionError, anthropic_APITimeoutError when no
 *            answer came back.
 * @exception anthropic_APIResponseValidationError when the answer is not JSON.
 * @exception anthropic_AnthropicError, anthropic_WorkloadIdentityError when
 *            the bearer token cannot be minted.
 * @exception KeyboardInterrupt when interrupted.
 */

sp_val *anthropic_client_messages_create(struct anthropic_client *client, const sp_val *params)
{
	int64_t max_tokens;

	if (spv_truthy(spv_get(params, "stream")))
		return static_cast<sp_val*>(sp_raise(&ValueError, "stream=True needs anthropic_client_messages_stream()"));

	max_tokens = spv_get_int(params, "max_tokens", 0);

	if (!spv_has(params, "timeout") && 3600.0 * (double)max_tokens / 128000 > 600)
		return static_cast<sp_val*>(sp_raise(&ValueError,
				"Streaming is required for operations that may take longer than 10 "
				"minutes. See "
				"https://docs.anthropic.com/en/api/errors#long-requests "
				"for more details"));

	return client->ops->request(client->self, "POST", "/v1/messages", params);
}

/**
 * @brief State of one accumulated stream.
 */

struct stream_acc {
	sp_val *snapshot;
	anthropic_client_text_fn on_text;
	void *text_ctx;
	anthropic_client_event_fn on_event;
	void *event_ctx;
};

/**
 * @brief Applies one event and relays it to the caller's callbacks.
 *
 * @param ctx    The struct stream_acc.
 * @param event  The event.
 * @return 0 to go on; positive to stop; negative with a pending error.
 */

static int accumulate(void *ctx, sp_val *event)
{
	struct stream_acc *acc = static_cast<struct stream_acc*>(ctx);
	sp_val *delta;
	int rc;

	if (acc->on_event) {
		rc = acc->on_event(acc->event_ctx, event);

		if (rc != 0)
			return rc;
	}

	acc->snapshot = anthropic_client_accumulate_event(acc->snapshot, event);

	if (!acc->snapshot)
		return -1;

	delta = spv_get(event, "delta");

	if (acc->on_text && sp_streq(spv_get_str(event, "type"), "content_block_delta") &&
	    sp_streq(spv_get_str(delta, "type"), "text_delta"))
		return acc->on_text(acc->text_ctx, spv_str_or(spv_get(delta, "text"), ""));

	return 0;
}

/**
 * @brief Creates a message, follows it as it streams and returns it whole.
 *
 * Sends params with "stream": true and reads the stream to its end, building
 * the message from the events: "message_start" gives its envelope, each
 * "content_block_start" appends a block, a "text_delta" extends a text
 * block's "text", the "input_json_delta" fragments of a tool_use block are
 * joined and decoded into its "input" (an empty dict when there are none),
 * "thinking_delta" and "signature_delta" fill a thinking block, a
 * "citations_delta" appends to a text block's "citations", and
 * "message_delta" sets "stop_reason", "stop_sequence" and the usage counts
 * it reports. on_event sees every event before it is applied, on_text every
 * text delta after it.
 *
 * @param client     The client.
 * @param params     The request, as for the non-streaming call.
 * @param on_text    Receives each text delta; may be NULL.
 * @param text_ctx   Context of on_text.
 * @param on_event   Receives each event; may be NULL.
 * @param event_ctx  Context of on_event.
 * @return The final message, shaped as the non-streaming answer; when a
 *         callback closed the stream, the message as accumulated so far.
 *         NULL with a pending error.
 * @exception TypeError when no credential could be resolved.
 * @exception anthropic_APIStatusError, anthropic_APIConnectionError,
 *            anthropic_APITimeoutError before the stream opens, after the
 *            retries.
 * @exception anthropic_APIStatusError when the stream carries an "error" event.
 * @exception anthropic_AnthropicError, anthropic_WorkloadIdentityError when
 *            the bearer token cannot be minted.
 * @exception openai_TransportError (one of its subtypes) when the connection
 *            fails or times out while the stream is read.
 * @exception RuntimeError when an event precedes "message_start".
 * @exception ValueError when a tool's streamed input is not valid JSON.
 * @exception JSONDecodeError when an event is not valid JSON.
 * @exception KeyboardInterrupt when interrupted; whatever a callback left
 *            pending.
 */

sp_val *anthropic_client_messages_stream(struct anthropic_client *client, const sp_val *params,
					 anthropic_client_text_fn on_text, void *text_ctx,
					 anthropic_client_event_fn on_event, void *event_ctx)
{
	struct stream_acc acc = { NULL, on_text, text_ctx, on_event, event_ctx };
	sp_val *request = params ? spv_copy(params) : spv_dict();

	spv_set_bool(request, "stream", true);

	if (client->ops->stream(client->self, "POST", "/v1/messages", request, accumulate,
				&acc) < 0)
		return NULL;

	return acc.snapshot ? acc.snapshot : spv_dict();
}

/** @brief Private key holding a tool block's raw input fragments while it streams. */

#define JSON_BUF_KEY "__json_buf"

/**
 * @brief Decodes the joined input fragments of a tool block.
 *
 * @param block   The content block.
 * @param strict  Raise when the text is not complete JSON; otherwise keep
 *                the previous input until it is.
 * @return 0, or -1 with a pending ValueError.
 */

static int decode_tool_input(sp_val *block, bool strict)
{
	const char *buffer = spv_get_str(block, JSON_BUF_KEY);
	sp_val *input;
	char *message;

	if (sp_empty(buffer))
		return 0;

	input = sp_json_loads(buffer);

	if (!input && sp_err()) {
		message = sp_strdup(sp_err_msg());
		sp_err_clear();

		if (!strict)
			return 0;

		return SP_RAISE_INT(&ValueError,
				    "Unable to parse tool parameter JSON from model. Please retry "
				    "your request or adjust your prompt. Error: %s. JSON: %s",
				    message, buffer);
	}

	spv_set(block, "input", input);

	return 0;
}

/**
 * @brief Applies one stream event to the message being accumulated.
 *
 * The rules are those listed with anthropic_client_messages_stream().
 *
 * @param snapshot  The message so far; NULL before "message_start".
 * @param event     The decoded event.
 * @return The updated message (snapshot itself once it exists); NULL with a
 *         pending error.
 * @exception RuntimeError when snapshot is NULL and the event is not
 *            "message_start".
 * @exception ValueError when a tool's streamed input is not valid JSON.
 */

sp_val *anthropic_client_accumulate_event(sp_val *snapshot, const sp_val *event)
{
	const char *type = spv_get_str(event, "type");
	sp_val *content, *block, *delta, *usage, *event_usage, *citations, *value;
	const char *delta_type, *block_type;
	static const char *const optional_counts[] = { "input_tokens",
						       "cache_creation_input_tokens",
						       "cache_read_input_tokens", "server_tool_use",
						       "output_tokens_details" };
	size_t i;

	if (!snapshot) {
		if (sp_streq(type, "message_start"))
			return spv_deepcopy(spv_get(event, "message"));

		return static_cast<sp_val*>(sp_raise(&RuntimeError, "Unexpected event order, got %s before "
				"\"message_start\"", sp_or(type, "None")));
	}

	content = spv_setdefault(snapshot, "content", spv_list());

	if (sp_streq(type, "content_block_start")) {
		spv_append(content, spv_deepcopy(spv_get(event, "content_block")));
	} else if (sp_streq(type, "content_block_delta")) {
		block = spv_at(content, spv_get_int(event, "index", 0));
		delta = spv_get(event, "delta");
		delta_type = spv_get_str(delta, "type");
		block_type = spv_get_str(block, "type");

		if (sp_streq(delta_type, "text_delta")) {
			if (sp_streq(block_type, "text"))
				spv_set_str(block, "text",
					    sp_cat(spv_str_or(spv_get(block, "text"), ""),
						   spv_str_or(spv_get(delta, "text"), ""), NULL));
		} else if (sp_streq(delta_type, "input_json_delta")) {
			if (sp_streq(block_type, "tool_use") ||
			    sp_streq(block_type, "server_tool_use")) {
				spv_set_str(block, JSON_BUF_KEY,
					    sp_cat(spv_str_or(spv_get(block, JSON_BUF_KEY), ""),
						   spv_str_or(spv_get(delta, "partial_json"), ""),
						   NULL));

				if (decode_tool_input(block, false) < 0)
					return NULL;
			}
		} else if (sp_streq(delta_type, "citations_delta")) {
			if (sp_streq(block_type, "text")) {
				citations = spv_get(block, "citations");

				if (!spv_truthy(citations)) {
					citations = spv_list();
					spv_set(block, "citations", citations);
				}

				spv_append(citations, spv_get(delta, "citation"));
			}
		} else if (sp_streq(delta_type, "thinking_delta")) {
			if (sp_streq(block_type, "thinking"))
				spv_set_str(block, "thinking",
					    sp_cat(spv_str_or(spv_get(block, "thinking"), ""),
						   spv_str_or(spv_get(delta, "thinking"), ""), NULL));
		} else if (sp_streq(delta_type, "signature_delta")) {
			if (sp_streq(block_type, "thinking"))
				spv_set(block, "signature", spv_get(delta, "signature"));
		}
	} else if (sp_streq(type, "content_block_stop")) {
		block = spv_at(content, spv_get_int(event, "index", 0));

		if (spv_has(block, JSON_BUF_KEY)) {
			if (decode_tool_input(block, true) < 0)
				return NULL;

			spv_del(block, JSON_BUF_KEY);
		}
	} else if (sp_streq(type, "message_delta")) {
		delta = spv_get(event, "delta");
		spv_set(snapshot, "stop_reason", spv_get(delta, "stop_reason"));
		spv_set(snapshot, "stop_sequence", spv_get(delta, "stop_sequence"));

		if (spv_has(delta, "stop_details"))
			spv_set(snapshot, "stop_details", spv_get(delta, "stop_details"));

		value = spv_get(delta, "container");

		if (value && !spv_is_none(value))
			spv_set(snapshot, "container", value);

		usage = spv_setdefault(snapshot, "usage", spv_dict());
		event_usage = spv_get(event, "usage");
		spv_set(usage, "output_tokens", spv_get(event_usage, "output_tokens"));

		/*
		 * Usage counts on a message_delta are cumulative totals; optional
		 * ones are omitted when not applicable, and then the message_start
		 * value survives.
		 */

		for (i = 0; i < SP_ARRAY_LEN(optional_counts); i++) {
			value = spv_get(event_usage, optional_counts[i]);

			if (value && !spv_is_none(value))
				spv_set(usage, optional_counts[i], value);
		}
	}

	return snapshot;
}

/**
 * @brief The error type of a status.
 *
 * @param status  The HTTP status.
 * @return The type.
 */

static const struct sp_exc_type *status_type(int64_t status)
{
	switch (status) {
	case 400:
		return &anthropic_BadRequestError;
	case 401:
		return &anthropic_AuthenticationError;
	case 403:
		return &anthropic_PermissionDeniedError;
	case 404:
		return &anthropic_NotFoundError;
	case 409:
		return &anthropic_ConflictError;
	case 413:
		return &anthropic_RequestTooLargeError;
	case 422:
		return &anthropic_UnprocessableEntityError;
	case 429:
		return &anthropic_RateLimitError;
	case 529:
		return &anthropic_OverloadedError;
	}

	return status >= 500 ? &anthropic_InternalServerError : &anthropic_APIStatusError;
}

/**
 * @brief Looks a header up in a dict of headers, whatever its case.
 *
 * @param headers  Dict of headers, or NULL.
 * @param name     Lower-case name.
 * @return The value, or NULL.
 */

static const char *header_get(const sp_val *headers, const char *name)
{
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(headers, key, value) {
		if (sp_streq(sp_lower(key), name))
			return spv_to_str(value);
	}

	return NULL;
}

/**
 * @brief Raises a status error with its message already built.
 *
 * @param status   The status of the response.
 * @param headers  Its headers, or NULL.
 * @param text     Its body text, or NULL.
 * @param message  The message.
 * @param body     The decoded body, or NULL.
 * @return NULL, with the error pending.
 */

static void *raise_status(int64_t status, const sp_val *headers, const char *text,
			  const char *message, sp_val *body)
{
	sp_val *lowered = spv_dict(), *value, *error, *payload;
	const char *key;

	SPV_DICT_FOREACH(headers, key, value)
		spv_set(lowered, sp_lower(key), value);

	error = spv_is_dict(body) ? spv_get(body, "error") : NULL;
	payload = spv_dict_of(
		"message", spv_str(message), "body", body, "status_code", spv_int(status),
		"request_id", header_get(headers, "request-id")
				      ? spv_str(header_get(headers, "request-id")) : NULL,
		"type", spv_is_dict(error) ? spv_get(error, "type") : NULL,
		"response", spv_dict_of("status_code", spv_int(status), "headers", lowered,
					"text", text ? spv_str(text) : NULL, NULL),
		NULL);

	return sp_raise_with(status_type(status), payload, "%s", message);
}

/**
 * @brief Raises the error of a 4xx or 5xx response.
 *
 * @param status   The HTTP status.
 * @param headers  The response headers as a dict of str, or NULL.
 * @param text     The response body, or NULL when it could not be read.
 * @return Always NULL, with the error pending.
 * @exception anthropic_APIStatusError or its subtype for the status.
 */

void *anthropic_client_raise_status_error(int64_t status, const sp_val *headers, const char *text)
{
	sp_val *body = NULL;
	char *message, *stripped;

	if (!text)
		return raise_status(status, headers, text, sp_fmt("Error code: %lld",
								  (long long)status), NULL);

	stripped = sp_strip(text);
	body = sp_json_loads(stripped);

	if (body || !sp_err()) {
		message = sp_fmt("Error code: %lld - %s", (long long)status, spv_to_str(body));
	} else {
		sp_err_clear();
		body = spv_str(stripped);
		message = *stripped ? stripped : sp_fmt("Error code: %lld", (long long)status);
	}

	return raise_status(status, headers, text, message, body);
}

/**
 * @brief Raises a connection or timeout error after the retries.
 *
 * @param timeout  Whether the failure was a timeout.
 * @return NULL, with the error pending.
 */

static void *raise_connection_error(bool timeout)
{
	const char *message = timeout
		? "Request timed out or interrupted. This could be due to a network timeout, "
		  "dropped connection, or request cancellation. See "
		  "https://docs.anthropic.com/en/api/errors#long-requests for more details."
		: "Connection error.";

	return sp_raise_with(timeout ? &anthropic_APITimeoutError : &anthropic_APIConnectionError,
			     spv_dict_of("message", spv_str(message), "body", NULL, NULL), "%s",
			     message);
}

/**
 * @brief Adds or replaces a header, names compared without case.
 *
 * @param headers  Dict of headers.
 * @param name     The header.
 * @param value    Its value; NULL removes it.
 */

static void header_put(sp_val *headers, const char *name, const char *value)
{
	struct sp_strv *keys = spv_keys(headers);
	size_t i;

	for (i = 0; i < keys->len; i++) {
		if (sp_streq(sp_lower(keys->items[i]), sp_lower(name)))
			spv_del(headers, keys->items[i]);
	}

	if (value)
		spv_set_str(headers, name, value);
}

/**
 * @brief Adds the entries of a dict of headers; a None value removes one.
 *
 * @param headers  Dict of headers being built.
 * @param more     Dict to add, or NULL.
 */

static void header_put_all(sp_val *headers, const sp_val *more)
{
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(more, key, value)
		header_put(headers, key, spv_is_none(value) ? NULL : spv_to_str(value));
}

/**
 * @brief Builds the HTTP request of a call, authentication included.
 *
 * @param client  The client.
 * @param method  The method.
 * @param path    Path under the base URL.
 * @param params  The request dict.
 * @return The request; NULL with a pending error.
 * @exception TypeError when no credential is available.
 * @exception anthropic_AnthropicError, anthropic_WorkloadIdentityError when a
 *            token cannot be minted.
 */

static struct sp_http_req *prepare(struct anthropic_client *client, const char *method,
				   const char *path, const sp_val *params)
{
	static const char *const options[] = { "extra_headers", "extra_query", "extra_body",
					       "timeout" };
	sp_val *headers = spv_dict(), *body = spv_dict(), *value, *timeout;
	struct sp_strv *flags;
	struct sp_http_req *req;
	const char *key, *token, *beta, *url;
	bool option;
	char *text;
	size_t i;

	SPV_DICT_FOREACH(params, key, value) {
		option = false;

		for (i = 0; i < SP_ARRAY_LEN(options); i++)
			option = option || sp_streq(key, options[i]);

		if (!option)
			spv_set(body, key, value);
	}

	spv_update(body, spv_get(params, "extra_body"));

	header_put(headers, "Accept", "application/json");
	header_put(headers, "Content-Type", "application/json");
	header_put(headers, "User-Agent", OPENAI_CLIENT_USER_AGENT);

	if (client->api_key)
		header_put(headers, "X-Api-Key", client->api_key);

	if (client->auth_token)
		header_put(headers, "Authorization", sp_cat("Bearer ", client->auth_token, NULL));

	header_put(headers, "anthropic-version", ANTHROPIC_CLIENT_API_VERSION);
	header_put_all(headers, client->default_headers);
	header_put_all(headers, spv_get(params, "extra_headers"));

	/* A static credential shadows the credentials: no token is minted then. */

	if (!header_get(headers, "x-api-key") && !header_get(headers, "authorization")) {
		if (!client->credentials)
			return static_cast<struct sp_http_req*>(sp_raise(&TypeError,
					"\"Could not resolve authentication method. Expected one of "
					"api_key, auth_token, or credentials to be set. Or for one of "
					"the `X-Api-Key` or `Authorization` headers to be explicitly "
					"omitted\""));

		token = cached_token(client->credentials);

		if (!token)
			return NULL;

		header_put(headers, "Authorization", sp_cat("Bearer ", token, NULL));
		beta = header_get(headers, "anthropic-beta");
		flags = sp_strv_new();

		if (beta) {
			struct sp_strv *parts = sp_split(beta, ",");

			for (i = 0; i < parts->len; i++) {
				if (!sp_empty(sp_strip(parts->items[i])))
					sp_strv_push(flags, sp_strip(parts->items[i]));
			}
		}

		if (!sp_strv_contains(flags, ANTHROPIC_CLIENT_OAUTH_BETA)) {
			sp_strv_push(flags, ANTHROPIC_CLIENT_OAUTH_BETA);
			header_put(headers, "anthropic-beta", sp_join(", ", flags));
		}
	}

	url = sp_cat(client->base_url, path[0] == '/' ? path + 1 : path, NULL);
	req = sp_http_req_new(method, url);

	SPV_DICT_FOREACH(headers, key, value)
		sp_http_req_header(req, key, spv_to_str(value));

	if (!sp_streq(method, "GET")) {
		text = sp_json_dumps_ex(body, SP_JSON_UNICODE | SP_JSON_COMPACT, -1);

		if (!text)
			return NULL;

		req->body = text;
		req->body_len = strlen(text);
	}

	timeout = spv_get(params, "timeout");

	if (spv_is_number(timeout)) {
		req->read_timeout = spv_as_float(timeout, 0) > 0 ? spv_as_float(timeout, 0) : 0;
		req->connect_timeout = req->read_timeout;
	} else {
		req->read_timeout = client->timeout > 0 ? client->timeout : 0;
		req->connect_timeout = client->connect_timeout > 0 ? client->connect_timeout : 0;
	}

	return req;
}

/**
 * @brief The headers of a response as a dict, the first value of each name kept.
 *
 * @param resp  The response.
 * @return A fresh dict of str.
 */

static sp_val *resp_headers(const struct sp_http_resp *resp)
{
	sp_val *result = spv_dict();
	char *name, *value;
	size_t i;

	for (i = 0; resp && resp->headers && i < resp->headers->len; i++) {
		if (sp_partition(resp->headers->items[i], ":", &name, &value) &&
		    !spv_has(result, sp_strip(name)))
			spv_set_str(result, sp_strip(name), sp_strip(value));
	}

	return result;
}

/**
 * @brief State of one streamed exchange.
 */

struct stream_state {
	anthropic_client_event_fn on_event;
	void *ctx;
	int status;           /**< Status of the response. */
	bool opened;          /**< The response started with a success status. */
	bool closed;          /**< A callback ended the stream on purpose. */
	bool failed;          /**< The error pending came from processing an event. */
	sp_val *headers;      /**< Headers of the response. */
	struct sp_buf *error_body;
	struct sp_sse *sse;
};

/**
 * @brief Notes the status of the response before its body.
 *
 * @param ctx   The struct stream_state.
 * @param resp  The response head.
 * @return 0.
 */

static int stream_response(void *ctx, const struct sp_http_resp *resp)
{
	struct stream_state *state = static_cast<struct stream_state*>(ctx);

	state->status = resp->status;
	state->opened = resp->status >= 200 && resp->status < 300;
	state->headers = resp_headers(resp);

	return 0;
}

/**
 * @brief Whether an event name carries a message event to deliver.
 *
 * @param name  The SSE event name.
 * @return true for the message stream's event names.
 */

static bool delivered_event(const char *name)
{
	static const char *const names[] = { "message_start", "message_delta", "message_stop",
					     "content_block_start", "content_block_delta",
					     "content_block_stop", "message", "completion" };
	size_t i;

	for (i = 0; name && i < SP_ARRAY_LEN(names); i++) {
		if (sp_streq(name, names[i]))
			return true;
	}

	return false;
}

/**
 * @brief Handles one complete event of the stream.
 *
 * @param state  The stream.
 * @param event  The event.
 * @return 0 to go on, positive to stop, -1 with a pending error.
 */

static int stream_event(struct stream_state *state, const struct sp_sse_event *event)
{
	sp_val *data;
	int rc;

	if (sp_streq(event->event, "error")) {
		data = sp_json_loads(event->data);

		if (!data && sp_err()) {
			sp_err_clear();
			raise_status(state->status, state->headers, event->data,
				     *event->data ? event->data
						  : sp_fmt("Error code: %d", state->status),
				     spv_str(event->data));
		} else {
			raise_status(state->status, state->headers, event->data, spv_to_str(data),
				     data);
		}

		return -1;
	}

	if (!delivered_event(event->event))
		return 0;

	data = sp_json_loads(event->data);

	if (!data && sp_err())
		return -1;

	if (spv_is_dict(data) && !spv_has(data, "type"))
		spv_set_str(data, "type", event->event);

	rc = state->on_event(state->ctx, data);

	if (rc < 0 && !sp_err())
		sp_raise(&RuntimeError, "stream callback failed");

	return rc;
}

/**
 * @brief Receives body bytes: events once opened, else the error body.
 *
 * @param ctx   The struct stream_state.
 * @param data  The bytes.
 * @param len   Their number.
 * @return 0 to go on; non-zero to stop the transfer.
 */

static int stream_data(void *ctx, const char *data, size_t len)
{
	struct stream_state *state = static_cast<struct stream_state*>(ctx);
	struct sp_sse_event *event;
	int rc;

	if (!state->opened) {
		sp_buf_addn(state->error_body, data, len);

		return 0;
	}

	sp_sse_feed(state->sse, data, len);

	while ((event = sp_sse_next(state->sse))) {
		rc = stream_event(state, event);

		if (rc < 0) {
			state->failed = true;

			return 1;
		}

		if (rc > 0) {
			state->closed = true;

			return 1;
		}
	}

	return 0;
}

/**
 * @brief Raises the bare transport error of a stream cut short.
 *
 * @return -1, with an openai_TransportError subtype pending.
 */

static int raise_stream_transport_error(void)
{
	const struct sp_exc_type *type;
	char *message = sp_strdup(sp_or(sp_err_msg(), ""));

	if (sp_err_is(&HTTPTimeoutError))
		type = &openai_ReadTimeout;
	else if (sp_err_is(&HTTPConnectError))
		type = &openai_ReadError;
	else
		type = &openai_RemoteProtocolError;

	sp_err_clear();
	sp_raise(type, "%s", message);

	return -1;
}

/**
 * @brief Does one call with the retry policy, streamed or collected.
 *
 * @param client  The client.
 * @param method  The method.
 * @param path    The path.
 * @param params  The request dict.
 * @param state   Stream state, or NULL to collect the body.
 * @return The final response; NULL with a pending error, or NULL without
 *         one when a callback ended the stream.
 */

static struct sp_http_resp *exchange(struct anthropic_client *client, const char *method,
				     const char *path, const sp_val *params,
				     struct stream_state *state)
{
	struct sp_http_resp *resp;
	struct sp_http_req *req;
	sp_val *headers;
	int64_t retries_taken;
	bool timeout, retry;

	for (retries_taken = 0;; retries_taken++) {
		req = prepare(client, method, path, params);

		if (!req)
			return NULL;

		if (state) {
			state->opened = false;
			state->error_body = sp_buf_new();
			state->sse = sp_sse_new();
			req->on_response = stream_response;
			req->response_ctx = state;
			req->on_data = stream_data;
			req->data_ctx = state;
		}

		resp = sp_http_request(req);

		if (!resp) {
			if (state && state->closed && sp_err_is(&HTTPAborted)) {
				sp_err_clear();

				return NULL;
			}

			if (state && state->failed)
				return NULL;

			if (state && state->opened) {
				if (sp_err_is(&HTTPError))
					raise_stream_transport_error();

				return NULL;
			}

			if (!sp_err_is(&HTTPError))
				return NULL;

			timeout = sp_err_is(&HTTPTimeoutError);
			sp_err_clear();

			if (retries_taken < client->max_retries) {
				client->sleep_fn(client->sleep_ctx,
						 openai_client_retry_delay(retries_taken, NULL,
									   sp_random_random(NULL)));
				SP_PROPAGATE(NULL);
				continue;
			}

			return static_cast<struct sp_http_resp*>(raise_connection_error(timeout));
		}

		if (resp->status < 400) {
			if (state)
				sp_sse_finish(state->sse);

			return resp;
		}

		headers = resp_headers(resp);

		/*
		 * A 401 with minted tokens drops the cached one and, on the first
		 * attempt, tries once more with a fresh token.
		 */

		retry = false;

		if (resp->status == 401 && client->credentials) {
			invalidate(client->credentials);
			retry = retries_taken == 0;
		}

		retry = retry || openai_client_should_retry(resp->status, headers);

		if (retries_taken < client->max_retries && retry) {
			client->sleep_fn(client->sleep_ctx,
					 openai_client_retry_delay(retries_taken, headers,
								   sp_random_random(NULL)));
			SP_PROPAGATE(NULL);
			continue;
		}

		return static_cast<struct sp_http_resp*>(anthropic_client_raise_status_error(resp->status, headers,
							   state ? sp_buf_str(state->error_body)
								 : resp->body));
	}
}

/**
 * @brief The HTTP implementation of the request entry.
 *
 * @param self    The client.
 * @param method  The method.
 * @param path    The path.
 * @param params  The request dict.
 * @return The decoded answer; NULL with a pending error.
 */

static sp_val *http_request(void *self, const char *method, const char *path,
			    const sp_val *params)
{
	struct sp_http_resp *resp = exchange(static_cast<struct anthropic_client*>(self), method, path, params, NULL);
	sp_val *value;

	if (!resp)
		return NULL;

	value = sp_json_loads(resp->body);

	if (!value && sp_err()) {
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise_with(&anthropic_APIResponseValidationError,
				     spv_dict_of("message",
						 spv_str("Data returned by API invalid for expected "
							 "schema."),
						 "body", spv_str(resp->body),
						 "status_code", spv_int(resp->status), NULL),
				     "Data returned by API invalid for expected schema."));
	}

	return value;
}

/**
 * @brief The HTTP implementation of the stream entry.
 *
 * @param self      The client.
 * @param method    The method.
 * @param path      The path.
 * @param params    The request dict.
 * @param on_event  Receives each event.
 * @param ctx       Its context.
 * @return 0, or -1 with a pending error.
 */

static int http_stream(void *self, const char *method, const char *path, const sp_val *params,
		       anthropic_client_event_fn on_event, void *ctx)
{
	struct stream_state state = { .on_event = on_event, .ctx = ctx };
	struct sp_http_resp *resp = exchange(static_cast<struct anthropic_client*>(self), method, path, params, &state);
	struct sp_sse_event *event;
	int rc;

	if (!resp)
		return sp_err() ? -1 : 0;

	while ((event = sp_sse_next(state.sse))) {
		rc = stream_event(&state, event);

		if (rc < 0)
			return -1;

		if (rc > 0)
			break;
	}

	return 0;
}
