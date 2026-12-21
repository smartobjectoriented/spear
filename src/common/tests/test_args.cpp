/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Command-line parsers of the harness's programs, and two made-up ones that
 * exercise the remaining argument forms. The expected namespaces, usage, help
 * and error texts are what the reference implementation gives for the same
 * declarations and the same command lines.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#include <common/sp_args.h>
#include <common/sp_test.h>

#define PARSER(...) Args::create(SP_TEMP(struct sp_args_parser_opt, { __VA_ARGS__ }))
#define ARG(p, names, ...) p->add(names, SP_TEMP(struct sp_args_opt, { __VA_ARGS__ }))
#define GARG(g, names, ...) g->add(names, SP_TEMP(struct sp_args_opt, { __VA_ARGS__ }))
#define FLAG(p, names, ...) ARG(p, names, .action = SP_ARGS_STORE_TRUE, __VA_ARGS__)
#define LIST(p, names, ...) ARG(p, names, .action = SP_ARGS_APPEND, .dflt = spv_list(), __VA_ARGS__)

/** One command line and what parsing it gives. */

struct parse_case {
	const char *parser;
	const char *argv;   /**< JSON list of the strings */
	bool known;         /**< unknown strings are handed back instead of refused */
	int status;         /**< exit status; -1 without exit, -2 for a raised ArgumentError */
	const char *ns;     /**< namespace as JSON with sorted keys, or the error's message */
	const char *extras; /**< the unknown strings as a JSON list, when known */
	const char *out;    /**< what was written on stdout */
	const char *err;    /**< what was written on stderr */
};

/** One usage or help text at a terminal width. */

struct text_case {
	const char *parser;
	bool help;           /**< the full help, else the usage alone */
	const char *columns; /**< COLUMNS; NULL for the 80 of a plain pipe */
	const char *text;
};

static const struct parse_case parse_cases[] = {
	{ "supervisor", "[\"plan.json\"]", false, -1,
	  "{\"api_base\": null, \"interval\": 5.0, \"journal\": false, \"model\": null, \"plan\": \"plan.json\", \"repair\": null, \"review\": null, \"reviewer\": \"predicate\", \"run\": false, \"state_dir\": \"/state\", \"status\": false, \"step\": false, \"stop\": false, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "supervisor", "[\"plan.json\", \"--run\", \"--interval\", \"2\"]", false, -1,
	  "{\"api_base\": null, \"interval\": 2.0, \"journal\": false, \"model\": null, \"plan\": \"plan.json\", \"repair\": null, \"review\": null, \"reviewer\": \"predicate\", \"run\": true, \"state_dir\": \"/state\", \"status\": false, \"step\": false, \"stop\": false, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "supervisor", "[\"--interval=0.25\", \"plan.json\", \"--state-dir\", \"/tmp/s\"]", false, -1,
	  "{\"api_base\": null, \"interval\": 0.25, \"journal\": false, \"model\": null, \"plan\": \"plan.json\", \"repair\": null, \"review\": null, \"reviewer\": \"predicate\", \"run\": false, \"state_dir\": \"/tmp/s\", \"status\": false, \"step\": false, \"stop\": false, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "supervisor", "[\"plan.json\", \"--rev\", \"accept\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: ambiguous option: --rev could match --review, --reviewer\n" },
	{ "supervisor", "[\"plan.json\", \"--review\", \"accept\", \"--reviewer=local\", \"--api-base\", \"http://h/v1\"]", false, -1,
	  "{\"api_base\": \"http://h/v1\", \"interval\": 5.0, \"journal\": false, \"model\": null, \"plan\": \"plan.json\", \"repair\": null, \"review\": \"accept\", \"reviewer\": \"local\", \"run\": false, \"state_dir\": \"/state\", \"status\": false, \"step\": false, \"stop\": false, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "supervisor", "[\"plan.json\", \"--re\", \"local\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: ambiguous option: --re could match --review, --reviewer, --repair\n" },
	{ "supervisor", "[\"plan.json\", \"--st\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: ambiguous option: --st could match --state-dir, --step, --status, --stop\n" },
	{ "supervisor", "[\"plan.json\", \"--sto\"]", false, -1,
	  "{\"api_base\": null, \"interval\": 5.0, \"journal\": false, \"model\": null, \"plan\": \"plan.json\", \"repair\": null, \"review\": null, \"reviewer\": \"predicate\", \"run\": false, \"state_dir\": \"/state\", \"status\": false, \"step\": false, \"stop\": true, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "supervisor", "[\"plan.json\", \"--review\", \"maybe\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: argument --review: invalid choice: 'maybe' (choose from 'accept', 'refuse')\n" },
	{ "supervisor", "[\"plan.json\", \"--interval\", \"fast\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: argument --interval: invalid float value: 'fast'\n" },
	{ "supervisor", "[]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: the following arguments are required: plan\n" },
	{ "supervisor", "[\"plan.json\", \"extra\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: unrecognized arguments: extra\n" },
	{ "supervisor", "[\"plan.json\", \"--interval\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: argument --interval: expected one argument\n" },
	{ "supervisor", "[\"plan.json\", \"--run=yes\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: argument --run: ignored explicit argument 'yes'\n" },
	{ "supervisor", "[\"plan.json\", \"--nope\", \"-z\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "spearka-supervisor: error: unrecognized arguments: --nope -z\n" },
	{ "supervisor", "[\"--\", \"--run\"]", false, -1,
	  "{\"api_base\": null, \"interval\": 5.0, \"journal\": false, \"model\": null, \"plan\": \"--run\", \"repair\": null, \"review\": null, \"reviewer\": \"predicate\", \"run\": false, \"state_dir\": \"/state\", \"status\": false, \"step\": false, \"stop\": false, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "supervisor", "[\"-h\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "\n"
	  "Drive an operator-authored plan over a bridge-driven SPEARKA session, one\n"
	  "authorized item at a time.\n"
	  "\n"
	  "positional arguments:\n"
	  "  plan                  the operator's plan JSON document\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --state-dir STATE_DIR\n"
	  "  --url URL\n"
	  "  --interval INTERVAL   seconds between polls in --run\n"
	  "  --step                advance the state machine by one transition, then stop\n"
	  "  --run                 run to done or blocked, with bounded polling\n"
	  "  --status              print the persisted state and exit\n"
	  "  --journal             print the step journal and exit\n"
	  "  --review {accept,refuse}\n"
	  "                        the operator's verdict on the item awaiting review\n"
	  "  --reviewer {predicate,local,openai}\n"
	  "                        who judges a finished turn: the plan's own predicate\n"
	  "                        (default), the local model at --api-base\n"
	  "                        (SPEARKA_API_BASE), or the OpenAI API with an\n"
	  "                        operator-configured key\n"
	  "                        (SPEARKA_SUPERVISOR_OPENAI_API_KEY -- transmits the\n"
	  "                        selected evidence to OpenAI, separate API usage); an\n"
	  "                        unavailable review parks the item for the operator\n"
	  "  --api-base API_BASE   the local OpenAI-compatible endpoint for --reviewer\n"
	  "                        local (default SPEARKA_API_BASE)\n"
	  "  --repair {local,openai}\n"
	  "                        the bounded-recovery repair architect for opt-in items\n"
	  "                        (max_attempts > 1): 'local' asks the operator's own\n"
	  "                        loopback endpoint (--api-base / SPEARKA_API_BASE,\n"
	  "                        --model) for one scoped corrective instruction per\n"
	  "                        eligible failure -- no credential, no cloud, same\n"
	  "                        explicit-model rules as --reviewer local. 'openai'\n"
	  "                        asks the explicitly selected API provider\n"
	  "                        (SPEARKA_SUPERVISOR_OPENAI_API_KEY in the controller's\n"
	  "                        environment, model via --model or\n"
	  "                        SPEARKA_SUPERVISOR_OPENAI_MODEL; a minimal redacted\n"
	  "                        projection of the failed turn's evidence is\n"
	  "                        transmitted off the machine, with separate API usage).\n"
	  "                        Without it, or for any item that did not opt in, no\n"
	  "                        retry is ever requested.\n"
	  "  --model MODEL         the model the endpoint serves (--reviewer local) or\n"
	  "                        the model called against the API (--reviewer openai:\n"
	  "                        SPEARKA_SUPERVISOR_OPENAI_MODEL when not given)\n"
	  "  --stop                record an explicit operator stop\n",
	  "" },
	{ "bridge", "[]", false, -1,
	  "{\"allow_arg\": null, \"allow_origin\": [], \"event_allow_private\": false, \"event_ca_file\": null, \"event_callback_host\": [], \"event_group\": [], \"host\": \"127.0.0.1\", \"launcher\": \"/app/spearka-chat.sh\", \"new_token\": false, \"port\": 8765, \"root\": [], \"spearka_arg\": [], \"state_dir\": \"/app\", \"thinking\": null, \"thinking_budget\": null}",
	  NULL,
	  "",
	  "" },
	{ "bridge", "[\"--port\", \"9000\", \"--root\", \"/a\", \"--root=/b\", \"--allow-arg\", \"--web\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT] [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG] [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR] [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET] [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private] [--event-ca-file EVENT_CA_FILE]\n"
	  "spearka-bridge: error: argument --allow-arg: expected one argument\n" },
	{ "bridge", "[\"--thinking\", \"bounded\", \"--thinking-budget\", \"2048\", \"--new-token\"]", false, -1,
	  "{\"allow_arg\": null, \"allow_origin\": [], \"event_allow_private\": false, \"event_ca_file\": null, \"event_callback_host\": [], \"event_group\": [], \"host\": \"127.0.0.1\", \"launcher\": \"/app/spearka-chat.sh\", \"new_token\": true, \"port\": 8765, \"root\": [], \"spearka_arg\": [], \"state_dir\": \"/app\", \"thinking\": \"bounded\", \"thinking_budget\": 2048}",
	  NULL,
	  "",
	  "" },
	{ "bridge", "[\"--thinking-b\", \"12\", \"--event-g\", \"ops\", \"--event-callback-host\", \".example.com\"]", false, -1,
	  "{\"allow_arg\": null, \"allow_origin\": [], \"event_allow_private\": false, \"event_ca_file\": null, \"event_callback_host\": [\".example.com\"], \"event_group\": [\"ops\"], \"host\": \"127.0.0.1\", \"launcher\": \"/app/spearka-chat.sh\", \"new_token\": false, \"port\": 8765, \"root\": [], \"spearka_arg\": [], \"state_dir\": \"/app\", \"thinking\": null, \"thinking_budget\": 12}",
	  NULL,
	  "",
	  "" },
	{ "bridge", "[\"--event\", \"x\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT] [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG] [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR] [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET] [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private] [--event-ca-file EVENT_CA_FILE]\n"
	  "spearka-bridge: error: ambiguous option: --event could match --event-group, --event-callback-host, --event-allow-private, --event-ca-file\n" },
	{ "bridge", "[\"--port\", \"80a\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT] [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG] [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR] [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET] [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private] [--event-ca-file EVENT_CA_FILE]\n"
	  "spearka-bridge: error: argument --port: invalid int value: '80a'\n" },
	{ "bridge", "[\"--allow\", \"x\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT] [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG] [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR] [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET] [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private] [--event-ca-file EVENT_CA_FILE]\n"
	  "spearka-bridge: error: ambiguous option: --allow could match --allow-arg, --allow-origin\n" },
	{ "bridge", "[\"--spearka-arg=--model=x\", \"--spearka-arg\", \"-v\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT] [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG] [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR] [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET] [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private] [--event-ca-file EVENT_CA_FILE]\n"
	  "spearka-bridge: error: argument --spearka-arg: expected one argument\n" },
	{ "bridge", "[\"--help\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT] [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG] [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR] [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET] [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private] [--event-ca-file EVENT_CA_FILE]\n"
	  "\n"
	  "A SPEARKA session driven over MCP, for an assistant that is not SPEARKA.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --host HOST\n"
	  "  --port PORT\n"
	  "  --root ROOT           a directory sessions may run in (repeatable; default:\n"
	  "                        the current directory)\n"
	  "  --spearka-arg SPEARKA_ARG\n"
	  "                        a spearka-chat argument given to every session\n"
	  "  --allow-arg ALLOW_ARG\n"
	  "                        a spearka-chat flag a client may add (repeatable)\n"
	  "  --state-dir STATE_DIR\n"
	  "  --allow-origin ALLOW_ORIGIN\n"
	  "                        an Origin a request may carry besides ChatGPT's\n"
	  "                        (repeatable)\n"
	  "  --launcher LAUNCHER\n"
	  "  --thinking {unrestricted,off,bounded}\n"
	  "                        the thinking profile of every session (default:\n"
	  "                        SPEARKA_THINKING, else unrestricted)\n"
	  "  --thinking-budget THINKING_BUDGET\n"
	  "                        reasoning tokens per model call, with --thinking\n"
	  "                        bounded\n"
	  "  --new-token           replace the stored token (invalidates the old URL)\n"
	  "  --event-group EVENT_GROUP\n"
	  "                        a supervision group whose turn ends are offered as MCP\n"
	  "                        events (repeatable; also read from\n"
	  "                        <state>/bridge/event-groups)\n"
	  "  --event-callback-host EVENT_CALLBACK_HOST\n"
	  "                        a host webhook callbacks may go to (repeatable;\n"
	  "                        '.example.com' for its subdomains; default: any public\n"
	  "                        host)\n"
	  "  --event-allow-private\n"
	  "                        test receivers only: allow callbacks to private and\n"
	  "                        loopback addresses\n"
	  "  --event-ca-file EVENT_CA_FILE\n"
	  "                        test receivers only: the CA their certificate is\n"
	  "                        checked against\n",
	  "" },
	{ "training", "[\"readiness\", \"--source\", \"/s\"]", false, -1,
	  "{\"command\": \"readiness\", \"exclude_project\": [], \"holdout_group\": [], \"include_project\": [], \"source\": \"/s\", \"test_percent\": 5, \"train_percent\": 90, \"validation_percent\": 5}",
	  NULL,
	  "",
	  "" },
	{ "training", "[\"freeze\", \"--source\", \"/s\", \"--output\", \"/o\", \"--include-project\", \"a\", \"--include-project\", \"b\", \"--train-percent\", \"80\", \"--dry-run\"]", false, -1,
	  "{\"base_model\": null, \"command\": \"freeze\", \"dry_run\": true, \"exclude_project\": [], \"hardware_report\": false, \"holdout_group\": [], \"include_project\": [\"a\", \"b\"], \"output\": \"/o\", \"profile\": \"qwen4_35b_a3b_sft\", \"report_only\": false, \"source\": \"/s\", \"target_hardware_json\": null, \"test_percent\": 5, \"tokenizer_path\": null, \"train_percent\": 80, \"validation_percent\": 5}",
	  NULL,
	  "",
	  "" },
	{ "training", "[\"freeze\", \"--source\", \"/s\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training freeze [-h] --source SOURCE\n"
	  "                               [--include-project INCLUDE_PROJECT]\n"
	  "                               [--exclude-project EXCLUDE_PROJECT]\n"
	  "                               [--holdout-group HOLDOUT_GROUP]\n"
	  "                               [--train-percent TRAIN_PERCENT]\n"
	  "                               [--validation-percent VALIDATION_PERCENT]\n"
	  "                               [--test-percent TEST_PERCENT] --output OUTPUT\n"
	  "                               [--profile {qwen4_35b_a3b_sft}]\n"
	  "                               [--base-model BASE_MODEL]\n"
	  "                               [--tokenizer-path TOKENIZER_PATH]\n"
	  "                               [--hardware-report]\n"
	  "                               [--target-hardware-json TARGET_HARDWARE_JSON]\n"
	  "                               [--dry-run] [--report-only]\n"
	  "spearka-training freeze: error: the following arguments are required: --output\n" },
	{ "training", "[\"freeze\", \"--source\", \"/s\", \"--output\", \"/o\", \"--profile\", \"other\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training freeze [-h] --source SOURCE\n"
	  "                               [--include-project INCLUDE_PROJECT]\n"
	  "                               [--exclude-project EXCLUDE_PROJECT]\n"
	  "                               [--holdout-group HOLDOUT_GROUP]\n"
	  "                               [--train-percent TRAIN_PERCENT]\n"
	  "                               [--validation-percent VALIDATION_PERCENT]\n"
	  "                               [--test-percent TEST_PERCENT] --output OUTPUT\n"
	  "                               [--profile {qwen4_35b_a3b_sft}]\n"
	  "                               [--base-model BASE_MODEL]\n"
	  "                               [--tokenizer-path TOKENIZER_PATH]\n"
	  "                               [--hardware-report]\n"
	  "                               [--target-hardware-json TARGET_HARDWARE_JSON]\n"
	  "                               [--dry-run] [--report-only]\n"
	  "spearka-training freeze: error: argument --profile: invalid choice: 'other' (choose from 'qwen4_35b_a3b_sft')\n" },
	{ "training", "[\"inspect-bundle\", \"/b\"]", false, -1,
	  "{\"bundle\": \"/b\", \"command\": \"inspect-bundle\"}",
	  NULL,
	  "",
	  "" },
	{ "training", "[\"validate-bundle\", \"/b\", \"--source\", \"/s\"]", false, -1,
	  "{\"bundle\": \"/b\", \"command\": \"validate-bundle\", \"source\": \"/s\"}",
	  NULL,
	  "",
	  "" },
	{ "training", "[\"validate-bundle\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training validate-bundle [-h] [--source SOURCE] bundle\n"
	  "spearka-training validate-bundle: error: the following arguments are required: bundle\n" },
	{ "training", "[]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training [-h]\n"
	  "                        {readiness,freeze,inspect-bundle,validate-bundle} ...\n"
	  "spearka-training: error: the following arguments are required: command\n" },
	{ "training", "[\"thaw\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training [-h]\n"
	  "                        {readiness,freeze,inspect-bundle,validate-bundle} ...\n"
	  "spearka-training: error: argument command: invalid choice: 'thaw' (choose from 'readiness', 'freeze', 'inspect-bundle', 'validate-bundle')\n" },
	{ "training", "[\"readiness\", \"--source\", \"/s\", \"--bogus\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training [-h]\n"
	  "                        {readiness,freeze,inspect-bundle,validate-bundle} ...\n"
	  "spearka-training: error: unrecognized arguments: --bogus\n" },
	{ "training", "[\"freeze\", \"-h\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: spearka-training freeze [-h] --source SOURCE\n"
	  "                               [--include-project INCLUDE_PROJECT]\n"
	  "                               [--exclude-project EXCLUDE_PROJECT]\n"
	  "                               [--holdout-group HOLDOUT_GROUP]\n"
	  "                               [--train-percent TRAIN_PERCENT]\n"
	  "                               [--validation-percent VALIDATION_PERCENT]\n"
	  "                               [--test-percent TEST_PERCENT] --output OUTPUT\n"
	  "                               [--profile {qwen4_35b_a3b_sft}]\n"
	  "                               [--base-model BASE_MODEL]\n"
	  "                               [--tokenizer-path TOKENIZER_PATH]\n"
	  "                               [--hardware-report]\n"
	  "                               [--target-hardware-json TARGET_HARDWARE_JSON]\n"
	  "                               [--dry-run] [--report-only]\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --source SOURCE\n"
	  "  --include-project INCLUDE_PROJECT\n"
	  "  --exclude-project EXCLUDE_PROJECT\n"
	  "  --holdout-group HOLDOUT_GROUP\n"
	  "  --train-percent TRAIN_PERCENT\n"
	  "  --validation-percent VALIDATION_PERCENT\n"
	  "  --test-percent TEST_PERCENT\n"
	  "  --output OUTPUT\n"
	  "  --profile {qwen4_35b_a3b_sft}\n"
	  "  --base-model BASE_MODEL\n"
	  "  --tokenizer-path TOKENIZER_PATH\n"
	  "  --hardware-report\n"
	  "  --target-hardware-json TARGET_HARDWARE_JSON\n"
	  "  --dry-run\n"
	  "  --report-only\n",
	  "" },
	{ "training", "[\"-h\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: spearka-training [-h]\n"
	  "                        {readiness,freeze,inspect-bundle,validate-bundle} ...\n"
	  "\n"
	  "Inspect readiness and freeze governed SPEARKA training bundles.\n"
	  "\n"
	  "positional arguments:\n"
	  "  {readiness,freeze,inspect-bundle,validate-bundle}\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n",
	  "" },
	{ "runner", "[]", false, -1,
	  "{\"acceptance_timeout\": 60, \"configuration\": \"full\", \"output\": null, \"real\": false, \"repetitions\": 1, \"report\": false, \"resume\": false, \"smoke\": false, \"tasks\": [], \"timeout\": 180}",
	  NULL,
	  "",
	  "" },
	{ "runner", "[\"--config\", \"no-memory\", \"--task\", \"t1\", \"--task\", \"t2\", \"--repetitions\", \"3\", \"--real\"]", false, -1,
	  "{\"acceptance_timeout\": 60, \"configuration\": \"no-memory\", \"output\": null, \"real\": true, \"repetitions\": 3, \"report\": false, \"resume\": false, \"smoke\": false, \"tasks\": [\"t1\", \"t2\"], \"timeout\": 180}",
	  NULL,
	  "",
	  "" },
	{ "runner", "[\"--conf\", \"full\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: test_args [-h]\n"
	  "                 [--configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}]\n"
	  "                 [--task TASKS] [--repetitions REPETITIONS] [--output OUTPUT]\n"
	  "                 [--real] [--smoke] [--timeout TIMEOUT]\n"
	  "                 [--acceptance-timeout ACCEPTANCE_TIMEOUT] [--resume]\n"
	  "                 [--report]\n"
	  "test_args: error: ambiguous option: --conf could match --configuration, --config\n" },
	{ "runner", "[\"--configuration=fast\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: test_args [-h]\n"
	  "                 [--configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}]\n"
	  "                 [--task TASKS] [--repetitions REPETITIONS] [--output OUTPUT]\n"
	  "                 [--real] [--smoke] [--timeout TIMEOUT]\n"
	  "                 [--acceptance-timeout ACCEPTANCE_TIMEOUT] [--resume]\n"
	  "                 [--report]\n"
	  "test_args: error: argument --configuration/--config: invalid choice: 'fast' (choose from 'full', 'production-default', 'no-explorer', 'no-reviewer', 'no-planning', 'no-compaction', 'full-tools', 'no-memory', 'no-repair')\n" },
	{ "runner", "[\"--re\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: test_args [-h]\n"
	  "                 [--configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}]\n"
	  "                 [--task TASKS] [--repetitions REPETITIONS] [--output OUTPUT]\n"
	  "                 [--real] [--smoke] [--timeout TIMEOUT]\n"
	  "                 [--acceptance-timeout ACCEPTANCE_TIMEOUT] [--resume]\n"
	  "                 [--report]\n"
	  "test_args: error: ambiguous option: --re could match --repetitions, --real, --resume, --report\n" },
	{ "runner", "[\"--rep\", \"2\", \"--smoke\", \"--timeout=30\", \"--acceptance-timeout\", \"5\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: test_args [-h]\n"
	  "                 [--configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}]\n"
	  "                 [--task TASKS] [--repetitions REPETITIONS] [--output OUTPUT]\n"
	  "                 [--real] [--smoke] [--timeout TIMEOUT]\n"
	  "                 [--acceptance-timeout ACCEPTANCE_TIMEOUT] [--resume]\n"
	  "                 [--report]\n"
	  "test_args: error: ambiguous option: --rep could match --repetitions, --report\n" },
	{ "runner", "[\"--repetitions\", \"-1\"]", false, -1,
	  "{\"acceptance_timeout\": 60, \"configuration\": \"full\", \"output\": null, \"real\": false, \"repetitions\": -1, \"report\": false, \"resume\": false, \"smoke\": false, \"tasks\": [], \"timeout\": 180}",
	  NULL,
	  "",
	  "" },
	{ "watch", "[]", false, -1,
	  "{\"interval\": 1.0, \"once\": false, \"session\": null, \"state_dir\": \"/state\", \"tail\": 4000, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "watch", "[\"abc-123\", \"--once\", \"--tail\", \"-1\"]", false, -1,
	  "{\"interval\": 1.0, \"once\": true, \"session\": \"abc-123\", \"state_dir\": \"/state\", \"tail\": -1, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "watch", "[\"--tail=-1\", \"s1\", \"--interval\", \"0.5\"]", false, -1,
	  "{\"interval\": 0.5, \"once\": false, \"session\": \"s1\", \"state_dir\": \"/state\", \"tail\": -1, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "watch", "[\"a\", \"b\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-connect watch [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                             [--interval INTERVAL] [--tail TAIL] [--once]\n"
	  "                             [session]\n"
	  "spearka-connect watch: error: unrecognized arguments: b\n" },
	{ "watch", "[\"-5\"]", false, -1,
	  "{\"interval\": 1.0, \"once\": false, \"session\": \"-5\", \"state_dir\": \"/state\", \"tail\": 4000, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  NULL,
	  "",
	  "" },
	{ "configure", "[\"--check\", \"--private\", \"/p\", \"--no-embed\"]", false, -1,
	  "{\"check\": true, \"no_embed\": true, \"no_private\": false, \"output\": \"/app/local.conf\", \"private\": \"/p\", \"state\": null, \"yes\": false}",
	  NULL,
	  "",
	  "" },
	{ "configure", "[\"--no-p\"]", false, -1,
	  "{\"check\": false, \"no_embed\": false, \"no_private\": true, \"output\": \"/app/local.conf\", \"private\": null, \"state\": null, \"yes\": false}",
	  NULL,
	  "",
	  "" },
	{ "configure", "[\"--state\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-configure [-h] [--check] [--yes] [--private DIR] [--no-private]\n"
	  "                         [--state DIR] [--no-embed] [--output FILE]\n"
	  "spearka-configure: error: argument --state: expected one argument\n" },
	{ "configure", "[\"-h\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: spearka-configure [-h] [--check] [--yes] [--private DIR] [--no-private]\n"
	  "                         [--state DIR] [--no-embed] [--output FILE]\n"
	  "\n"
	  "Write client/local.conf from what this machine has.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help     show this help message and exit\n"
	  "  --check        say whether local.conf still matches; write nothing\n"
	  "  --yes          replace a differing local.conf without asking\n"
	  "  --private DIR  the private tree (default: a sibling spearka-private/)\n"
	  "  --no-private   configure without a private tree\n"
	  "  --state DIR    session state directory (default: $HOME/.local/state/spearka)\n"
	  "  --no-embed     leave the embedding host out\n"
	  "  --output FILE\n",
	  "" },
	{ "corpora", "[\"--bake\", \"a,b\", \"--inherit-registry\", \"/base//reg/./x.json/\", \"out\"]", false, -1,
	  "{\"bake\": \"a,b\", \"inherit_registry\": \"/base/reg/x.json\", \"out\": \"out\", \"restrict_registry\": false}",
	  NULL,
	  "",
	  "" },
	{ "corpora", "[\"out\", \"--restrict-registry\"]", false, -1,
	  "{\"bake\": \"\", \"inherit_registry\": null, \"out\": \"out\", \"restrict_registry\": true}",
	  NULL,
	  "",
	  "" },
	{ "corpora", "[\"--restrict\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: test_args [-h] [--bake BAKE] [--restrict-registry]\n"
	  "                 [--inherit-registry INHERIT_REGISTRY]\n"
	  "                 out\n"
	  "test_args: error: the following arguments are required: out\n" },
	{ "preference", "[\"--source\", \"s\", \"--output\", \"o\", \"--split\", \"train\", \"--split\", \"test\"]", false, -1,
	  "{\"allow_external_web\": false, \"dry_run\": false, \"max_approximate_tokens\": 32768, \"output\": \"o\", \"profile\": \"paired_dpo\", \"project\": [], \"rebuild_index\": false, \"report_only\": false, \"source\": \"s\", \"split\": [\"train\", \"test\"], \"superseded_memory_id\": [], \"test_percent\": 5, \"train_percent\": 90, \"validation_percent\": 5}",
	  NULL,
	  "",
	  "" },
	{ "preference", "[\"--source\", \"s\", \"--output\", \"o\", \"--split\", \"dev\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training preference-export [-h] --source SOURCE --output OUTPUT\n"
	  "                                          [--profile {paired_dpo,unpaired_outcome}]\n"
	  "                                          [--train-percent TRAIN_PERCENT]\n"
	  "                                          [--validation-percent VALIDATION_PERCENT]\n"
	  "                                          [--test-percent TEST_PERCENT]\n"
	  "                                          [--max-approximate-tokens MAX_APPROXIMATE_TOKENS]\n"
	  "                                          [--project PROJECT]\n"
	  "                                          [--split {train,validation,test}]\n"
	  "                                          [--superseded-memory-id SUPERSEDED_MEMORY_ID]\n"
	  "                                          [--allow-external-web] [--dry-run]\n"
	  "                                          [--report-only] [--rebuild-index]\n"
	  "spearka-training preference-export: error: argument --split: invalid choice: 'dev' (choose from 'train', 'validation', 'test')\n" },
	{ "preference", "[\"--output\", \"o\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training preference-export [-h] --source SOURCE --output OUTPUT\n"
	  "                                          [--profile {paired_dpo,unpaired_outcome}]\n"
	  "                                          [--train-percent TRAIN_PERCENT]\n"
	  "                                          [--validation-percent VALIDATION_PERCENT]\n"
	  "                                          [--test-percent TEST_PERCENT]\n"
	  "                                          [--max-approximate-tokens MAX_APPROXIMATE_TOKENS]\n"
	  "                                          [--project PROJECT]\n"
	  "                                          [--split {train,validation,test}]\n"
	  "                                          [--superseded-memory-id SUPERSEDED_MEMORY_ID]\n"
	  "                                          [--allow-external-web] [--dry-run]\n"
	  "                                          [--report-only] [--rebuild-index]\n"
	  "spearka-training preference-export: error: the following arguments are required: --source\n" },
	{ "preference", "[]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training preference-export [-h] --source SOURCE --output OUTPUT\n"
	  "                                          [--profile {paired_dpo,unpaired_outcome}]\n"
	  "                                          [--train-percent TRAIN_PERCENT]\n"
	  "                                          [--validation-percent VALIDATION_PERCENT]\n"
	  "                                          [--test-percent TEST_PERCENT]\n"
	  "                                          [--max-approximate-tokens MAX_APPROXIMATE_TOKENS]\n"
	  "                                          [--project PROJECT]\n"
	  "                                          [--split {train,validation,test}]\n"
	  "                                          [--superseded-memory-id SUPERSEDED_MEMORY_ID]\n"
	  "                                          [--allow-external-web] [--dry-run]\n"
	  "                                          [--report-only] [--rebuild-index]\n"
	  "spearka-training preference-export: error: the following arguments are required: --source, --output\n" },
	{ "preference", "[\"--source\", \"s\", \"--output\", \"o\", \"--max-approximate-tokens\", \"1e3\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: spearka-training preference-export [-h] --source SOURCE --output OUTPUT\n"
	  "                                          [--profile {paired_dpo,unpaired_outcome}]\n"
	  "                                          [--train-percent TRAIN_PERCENT]\n"
	  "                                          [--validation-percent VALIDATION_PERCENT]\n"
	  "                                          [--test-percent TEST_PERCENT]\n"
	  "                                          [--max-approximate-tokens MAX_APPROXIMATE_TOKENS]\n"
	  "                                          [--project PROJECT]\n"
	  "                                          [--split {train,validation,test}]\n"
	  "                                          [--superseded-memory-id SUPERSEDED_MEMORY_ID]\n"
	  "                                          [--allow-external-web] [--dry-run]\n"
	  "                                          [--report-only] [--rebuild-index]\n"
	  "spearka-training preference-export: error: argument --max-approximate-tokens: invalid int value: '1e3'\n" },
	{ "standards", "[\"--profile\", \"reds\", \"out\"]", false, -1,
	  "{\"out\": \"out\", \"profile\": \"reds\", \"store\": null}",
	  NULL,
	  "",
	  "" },
	{ "standards", "[\"out\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: test_args [-h] --profile {public,reds,private} [--store STORE] out\n"
	  "test_args: error: the following arguments are required: --profile\n" },
	{ "standards", "[\"--profile\", \"secret\", \"out\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: test_args [-h] --profile {public,reds,private} [--store STORE] out\n"
	  "test_args: error: argument --profile: invalid choice: 'secret' (choose from 'public', 'reds', 'private')\n" },
	{ "tool", "[\"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": null, \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"-vvv\", \"-qx\", \"--add=2\", \"f\", \"1.5\", \"a\", \"--b\", \"-c\"]", false, -1,
	  "{\"add\": 2, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": 1.5, \"output\": null, \"pair\": null, \"q\": true, \"quiet\": false, \"remove\": null, \"rest\": [\"a\", \"--b\", \"-c\"], \"some\": null, \"tag\": [], \"verbose\": 3, \"x\": true}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"-qxo\", \"out.txt\", \"--remove\", \"3\", \"f\"]", false, -1,
	  "{\"add\": null, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": \"out.txt\", \"pair\": null, \"q\": true, \"quiet\": false, \"remove\": 3, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": true}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"-ofile\", \"-v\", \"--verbose\", \"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": \"file\", \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 2, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"-o=file\", \"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": \"file\", \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"-qv=1\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument -v/--verbose: ignored explicit argument '1'\n" },
	{ "tool", "[\"-qz\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: unrecognized arguments: -z\n" },
	{ "tool", "[\"--color\", \"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": true, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": null, \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"--no-color\", \"--level\", \"7\", \"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": false, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 7, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": null, \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"--level\", \"0\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument --level: '0' is not positive\n" },
	{ "tool", "[\"--level\", \"x\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument --level: invalid positive value: 'x'\n" },
	{ "tool", "[\"--pair\", \"1\", \"2.5\", \"--maybe\", \"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"yes\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": null, \"pair\": [1.0, 2.5], \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"--pair\", \"1\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument --pair: expected 2 arguments\n" },
	{ "tool", "[\"--maybe\", \"so\", \"--many\", \"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": [], \"maybe\": \"so\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": null, \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"--many\", \"a\", \"b\", \"--some\", \"1\", \"3\", \"--tag\", \"x\", \"y\", \"--tag\", \"z\", \"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": [\"a\", \"b\"], \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": 0.0, \"output\": null, \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": [1, 3], \"tag\": [\"x\", \"y\", \"z\"], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"--some\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument --some: expected at least one argument\n" },
	{ "tool", "[\"--some\", \"4\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument --some: invalid choice: 4 (choose from 1, 2, 3)\n" },
	{ "tool", "[\"--mode\", \"--flag-off\", \"--format\", \"json\", \"--quiet\", \"--add\", \"1\", \"f\"]", false, -1,
	  "{\"add\": 1, \"color\": null, \"first\": \"f\", \"flag\": false, \"format\": \"json\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"fast\", \"offset\": 0.0, \"output\": null, \"pair\": null, \"q\": false, \"quiet\": true, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"--quiet\", \"--loud\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument --loud: not allowed with argument --quiet\n" },
	{ "tool", "[\"--add\", \"1\", \"--remove\", \"2\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument --remove: not allowed with argument --add\n" },
	{ "tool", "[\"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: one of the arguments --add --remove is required\n" },
	{ "tool", "[\"--add\", \"1\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: the following arguments are required: first, rest\n" },
	{ "tool", "[\"--add\", \"1\", \"f\", \"-2.5\", \"--\", \"-x\"]", false, -1,
	  "{\"add\": 1, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": -2.5, \"output\": null, \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [\"-x\"], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"--add\", \"-3\", \"f\", \"-.5\"]", false, -1,
	  "{\"add\": -3, \"color\": null, \"first\": \"f\", \"flag\": true, \"format\": \"text\", \"hidden\": null, \"level\": 3, \"loud\": false, \"many\": null, \"maybe\": \"no\", \"mode\": \"slow\", \"offset\": -0.5, \"output\": null, \"pair\": null, \"q\": false, \"quiet\": false, \"remove\": null, \"rest\": [], \"some\": null, \"tag\": [], \"verbose\": 0, \"x\": false}",
	  NULL,
	  "",
	  "" },
	{ "tool", "[\"--hidden\", \"h\", \"--add\", \"1\", \"f\", \"--\", \"x\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument offset: invalid float value: 'x'\n" },
	{ "tool", "[\"--version\"]", false, 0,
	  NULL,
	  NULL,
	  "tool 1.2\n",
	  "" },
	{ "tool", "[\"--help\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "\n"
	  "Exercise every argument form.\n"
	  "\n"
	  "  kept   as typed\n"
	  "\n"
	  "positional arguments:\n"
	  "  first\n"
	  "  offset\n"
	  "  rest\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  -v, --verbose         more output (repeatable)\n"
	  "  -q\n"
	  "  -x\n"
	  "  -o FILE, --output FILE\n"
	  "  --version             show program's version number and exit\n"
	  "  --color, --no-color   colour the output\n"
	  "  --level LEVEL         depth, 100% positive (default: 3)\n"
	  "  --pair LOW HIGH\n"
	  "  --maybe [MAYBE]\n"
	  "  --many [MANY ...]\n"
	  "  --some {1,2,3} [{1,2,3} ...]\n"
	  "  --tag TAG [TAG ...]\n"
	  "  --mode\n"
	  "  --flag-off\n"
	  "  --add N\n"
	  "  --remove N\n"
	  "\n"
	  "output control:\n"
	  "  How results are written.\n"
	  "\n"
	  "  --format {json,text}  one of json, text\n"
	  "  --quiet\n"
	  "  --loud\n"
	  "\n"
	  "See tool --version.\n",
	  "" },
	{ "tool", "[\"--mode=x\", \"--add\", \"1\", \"f\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "tool: error: argument --mode: ignored explicit argument 'x'\n" },
	{ "vcs", "[]", false, -1,
	  "{\"command\": null, \"jobs\": 2, \"repo\": \".\"}",
	  NULL,
	  "",
	  "" },
	{ "vcs", "[\"add\", \"a.c\", \"b.c\", \"-f\"]", false, -1,
	  "{\"command\": \"add\", \"force\": true, \"func\": \"cmd_add\", \"jobs\": 2, \"paths\": [\"a.c\", \"b.c\"], \"repo\": \".\"}",
	  NULL,
	  "",
	  "" },
	{ "vcs", "[\"-j\", \"4\", \"a\", \"x\"]", false, -1,
	  "{\"command\": \"a\", \"force\": false, \"func\": \"cmd_add\", \"jobs\": 4, \"paths\": [\"x\"], \"repo\": \".\"}",
	  NULL,
	  "",
	  "" },
	{ "vcs", "[\"-j8\", \"--repo=/r\", \"commit\", \"-m\", \"msg\", \"--amend\"]", false, -1,
	  "{\"amend\": true, \"command\": \"commit\", \"func\": \"cmd_commit\", \"jobs\": 8, \"message\": \"msg\", \"repo\": \"/r\"}",
	  NULL,
	  "",
	  "" },
	{ "vcs", "[\"commit\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: vcs commit [-h] -m MESSAGE [--amend]\n"
	  "vcs commit: error: the following arguments are required: -m/--message\n" },
	{ "vcs", "[\"log\"]", false, -1,
	  "{\"command\": \"log\", \"jobs\": 2, \"n\": 10, \"repo\": \".\", \"revs\": [\"HEAD\"]}",
	  NULL,
	  "",
	  "" },
	{ "vcs", "[\"log\", \"-n\", \"3\", \"v1\", \"v2\"]", false, -1,
	  "{\"command\": \"log\", \"jobs\": 2, \"n\": 3, \"repo\": \".\", \"revs\": [\"v1\", \"v2\"]}",
	  NULL,
	  "",
	  "" },
	{ "vcs", "[\"push\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: vcs [-h] [--repo REPO] [--jobs JOBS] COMMAND ...\n"
	  "vcs: error: argument COMMAND: invalid choice: 'push' (choose from 'add', 'a', 'commit', 'log')\n" },
	{ "vcs", "[\"add\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: vcs add [-h] [--force] paths [paths ...]\n"
	  "vcs add: error: the following arguments are required: paths\n" },
	{ "vcs", "[\"-h\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: vcs [-h] [--repo REPO] [--jobs JOBS] COMMAND ...\n"
	  "\n"
	  "Track files.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --repo REPO           repository root (default: .)\n"
	  "  --jobs JOBS, -j JOBS  parallel jobs (default: 2)\n"
	  "\n"
	  "commands:\n"
	  "  What to do.\n"
	  "\n"
	  "  COMMAND\n"
	  "    add (a)             stage files\n"
	  "    commit              record staged files\n",
	  "" },
	{ "vcs", "[\"add\", \"-h\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: vcs add [-h] [--force] paths [paths ...]\n"
	  "\n"
	  "positional arguments:\n"
	  "  paths\n"
	  "\n"
	  "options:\n"
	  "  -h, --help   show this help message and exit\n"
	  "  --force, -f\n",
	  "" },
	{ "vcs", "[\"commit\", \"--help\"]", false, 0,
	  NULL,
	  NULL,
	  "usage: vcs commit [-h] -m MESSAGE [--amend]\n"
	  "\n"
	  "Record.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  -m MESSAGE, --message MESSAGE\n"
	  "  --amend\n",
	  "" },
	{ "vcs", "[\"log\", \"--oneline\", \"x\", \"--graph\"]", true, -1,
	  "{\"command\": \"log\", \"jobs\": 2, \"n\": 10, \"repo\": \".\", \"revs\": [\"x\"]}",
	  "[\"--oneline\", \"--graph\"]",
	  "",
	  "" },
	{ "vcs", "[\"--bare\", \"log\", \"-n2\"]", true, -1,
	  "{\"command\": \"log\", \"jobs\": 2, \"n\": 2, \"repo\": \".\", \"revs\": [\"HEAD\"]}",
	  "[\"--bare\"]",
	  "",
	  "" },
	{ "vcs", "[\"log\", \"--oneline\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: vcs [-h] [--repo REPO] [--jobs JOBS] COMMAND ...\n"
	  "vcs: error: unrecognized arguments: --oneline\n" },
	{ "supervisor", "[\"plan.json\", \"--foo\", \"bar\", \"--run\"]", true, -1,
	  "{\"api_base\": null, \"interval\": 5.0, \"journal\": false, \"model\": null, \"plan\": \"plan.json\", \"repair\": null, \"review\": null, \"reviewer\": \"predicate\", \"run\": true, \"state_dir\": \"/state\", \"status\": false, \"step\": false, \"stop\": false, \"url\": \"http://127.0.0.1:8765/mcp\"}",
	  "[\"--foo\", \"bar\"]",
	  "",
	  "" },
	{ "strict", "[]", false, -1,
	  "{\"alpha\": null, \"alphabet\": null, \"files\": [], \"number\": -1}",
	  NULL,
	  "",
	  "" },
	{ "strict", "[\"a\", \"b\", \"-n\", \"5\"]", false, -1,
	  "{\"alpha\": null, \"alphabet\": null, \"files\": [\"a\", \"b\"], \"number\": 5}",
	  NULL,
	  "",
	  "" },
	{ "strict", "[\"--alpha\", \"1\", \"--alphabet=z\", \"f\"]", false, -1,
	  "{\"alpha\": 1, \"alphabet\": \"z\", \"files\": [\"f\"], \"number\": -1}",
	  NULL,
	  "",
	  "" },
	{ "strict", "[\"--alph\", \"1\"]", true, -1,
	  "{\"alpha\": null, \"alphabet\": null, \"files\": [\"1\"], \"number\": -1}",
	  "[\"--alph\"]",
	  "",
	  "" },
	{ "strict", "[\"--alpha\", \"one\"]", false, -2,
	  "argument --alpha: invalid int value: 'one'",
	  NULL,
	  "",
	  "" },
	{ "strict", "[\"--alpha\"]", false, -2,
	  "argument --alpha: expected one argument",
	  NULL,
	  "",
	  "" },
	{ "strict", "[\"-n\", \"-7\", \"--\", \"-n\"]", false, -1,
	  "{\"alpha\": null, \"alphabet\": null, \"files\": [\"-n\"], \"number\": -7}",
	  NULL,
	  "",
	  "" },
	{ "strict", "[\"--zeta\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: strict [options] FILE...\n"
	  "strict: error: unrecognized arguments: --zeta\n" },
	{ "words", "[\"1\", \"2\", \"-l\", \"v\"]", false, -1,
	  "{\"blank\": null, \"choice\": null, \"long_option_name_number_one\": \"v\", \"pos\": [1, 2], \"x\": \"\\u00e9\"}",
	  NULL,
	  "",
	  "" },
	{ "words", "[\"--choice\", \"d\", \"1\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: words [-h] [--long-option-name-number-one VALUE-OF-OPTION] [--x X]\n"
	  "             [--choice {a-b,c}] [--blank BLANK]\n"
	  "             pos [pos ...]\n"
	  "words: error: argument --choice: invalid choice: 'd' (choose from 'a-b', 'c')\n" },
	{ "typed", "[\"--count\", \"2\", \"0.5\"]", false, -1,
	  "{\"count\": 2, \"ratio\": 0.5}",
	  NULL,
	  "",
	  "" },
	{ "typed", "[\"x\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: typed [-h] [--count int] float\n"
	  "typed: error: argument ratio: invalid float value: 'x'\n" },
	{ "mutex", "[\"--d\"]", false, -1,
	  "{\"a\": false, \"b\": null, \"c\": null, \"d\": 1, \"e\": null, \"only\": null, \"target\": null}",
	  NULL,
	  "",
	  "" },
	{ "mutex", "[\"--a\", \"--c\", \"--d\"]", false, -1,
	  "{\"a\": true, \"b\": null, \"c\": null, \"d\": 1, \"e\": null, \"only\": null, \"target\": null}",
	  NULL,
	  "",
	  "" },
	{ "mutex", "[\"--only\", \"x\"]", false, -1,
	  "{\"a\": false, \"b\": null, \"c\": null, \"d\": null, \"e\": null, \"only\": \"x\", \"target\": null}",
	  NULL,
	  "",
	  "" },
	{ "mutex", "[\"--a\", \"--b\", \"1\", \"--d\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: mutex [-h] [--a | --c [C]] --d [--e E | target]\n"
	  "mutex: error: argument --b: not allowed with argument --a\n" },
	{ "mutex", "[\"--e\", \"1\", \"t\", \"--d\"]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: mutex [-h] [--a | --c [C]] --d [--e E | target]\n"
	  "mutex: error: argument target: not allowed with argument --e\n" },
	{ "mutex", "[\"--c\", \"--d\"]", false, -1,
	  "{\"a\": false, \"b\": null, \"c\": null, \"d\": 1, \"e\": null, \"only\": null, \"target\": null}",
	  NULL,
	  "",
	  "" },
	{ "mutex", "[]", false, 2,
	  NULL,
	  NULL,
	  "",
	  "usage: mutex [-h] [--a | --c [C]] --d [--e E | target]\n"
	  "mutex: error: one of the arguments --d is required\n" },
};

static const struct text_case text_cases[] = {
	{ "supervisor", false, NULL,
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n" },
	{ "supervisor", true, NULL,
	  "usage: spearka-supervisor [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                          [--interval INTERVAL] [--step] [--run] [--status]\n"
	  "                          [--journal] [--review {accept,refuse}]\n"
	  "                          [--reviewer {predicate,local,openai}]\n"
	  "                          [--api-base API_BASE] [--repair {local,openai}]\n"
	  "                          [--model MODEL] [--stop]\n"
	  "                          plan\n"
	  "\n"
	  "Drive an operator-authored plan over a bridge-driven SPEARKA session, one\n"
	  "authorized item at a time.\n"
	  "\n"
	  "positional arguments:\n"
	  "  plan                  the operator's plan JSON document\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --state-dir STATE_DIR\n"
	  "  --url URL\n"
	  "  --interval INTERVAL   seconds between polls in --run\n"
	  "  --step                advance the state machine by one transition, then stop\n"
	  "  --run                 run to done or blocked, with bounded polling\n"
	  "  --status              print the persisted state and exit\n"
	  "  --journal             print the step journal and exit\n"
	  "  --review {accept,refuse}\n"
	  "                        the operator's verdict on the item awaiting review\n"
	  "  --reviewer {predicate,local,openai}\n"
	  "                        who judges a finished turn: the plan's own predicate\n"
	  "                        (default), the local model at --api-base\n"
	  "                        (SPEARKA_API_BASE), or the OpenAI API with an\n"
	  "                        operator-configured key\n"
	  "                        (SPEARKA_SUPERVISOR_OPENAI_API_KEY -- transmits the\n"
	  "                        selected evidence to OpenAI, separate API usage); an\n"
	  "                        unavailable review parks the item for the operator\n"
	  "  --api-base API_BASE   the local OpenAI-compatible endpoint for --reviewer\n"
	  "                        local (default SPEARKA_API_BASE)\n"
	  "  --repair {local,openai}\n"
	  "                        the bounded-recovery repair architect for opt-in items\n"
	  "                        (max_attempts > 1): 'local' asks the operator's own\n"
	  "                        loopback endpoint (--api-base / SPEARKA_API_BASE,\n"
	  "                        --model) for one scoped corrective instruction per\n"
	  "                        eligible failure -- no credential, no cloud, same\n"
	  "                        explicit-model rules as --reviewer local. 'openai'\n"
	  "                        asks the explicitly selected API provider\n"
	  "                        (SPEARKA_SUPERVISOR_OPENAI_API_KEY in the controller's\n"
	  "                        environment, model via --model or\n"
	  "                        SPEARKA_SUPERVISOR_OPENAI_MODEL; a minimal redacted\n"
	  "                        projection of the failed turn's evidence is\n"
	  "                        transmitted off the machine, with separate API usage).\n"
	  "                        Without it, or for any item that did not opt in, no\n"
	  "                        retry is ever requested.\n"
	  "  --model MODEL         the model the endpoint serves (--reviewer local) or\n"
	  "                        the model called against the API (--reviewer openai:\n"
	  "                        SPEARKA_SUPERVISOR_OPENAI_MODEL when not given)\n"
	  "  --stop                record an explicit operator stop\n" },
	{ "bridge", false, NULL,
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT] [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG] [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR] [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET] [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private] [--event-ca-file EVENT_CA_FILE]\n" },
	{ "bridge", true, NULL,
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT] [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG] [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR] [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET] [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private] [--event-ca-file EVENT_CA_FILE]\n"
	  "\n"
	  "A SPEARKA session driven over MCP, for an assistant that is not SPEARKA.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --host HOST\n"
	  "  --port PORT\n"
	  "  --root ROOT           a directory sessions may run in (repeatable; default:\n"
	  "                        the current directory)\n"
	  "  --spearka-arg SPEARKA_ARG\n"
	  "                        a spearka-chat argument given to every session\n"
	  "  --allow-arg ALLOW_ARG\n"
	  "                        a spearka-chat flag a client may add (repeatable)\n"
	  "  --state-dir STATE_DIR\n"
	  "  --allow-origin ALLOW_ORIGIN\n"
	  "                        an Origin a request may carry besides ChatGPT's\n"
	  "                        (repeatable)\n"
	  "  --launcher LAUNCHER\n"
	  "  --thinking {unrestricted,off,bounded}\n"
	  "                        the thinking profile of every session (default:\n"
	  "                        SPEARKA_THINKING, else unrestricted)\n"
	  "  --thinking-budget THINKING_BUDGET\n"
	  "                        reasoning tokens per model call, with --thinking\n"
	  "                        bounded\n"
	  "  --new-token           replace the stored token (invalidates the old URL)\n"
	  "  --event-group EVENT_GROUP\n"
	  "                        a supervision group whose turn ends are offered as MCP\n"
	  "                        events (repeatable; also read from\n"
	  "                        <state>/bridge/event-groups)\n"
	  "  --event-callback-host EVENT_CALLBACK_HOST\n"
	  "                        a host webhook callbacks may go to (repeatable;\n"
	  "                        '.example.com' for its subdomains; default: any public\n"
	  "                        host)\n"
	  "  --event-allow-private\n"
	  "                        test receivers only: allow callbacks to private and\n"
	  "                        loopback addresses\n"
	  "  --event-ca-file EVENT_CA_FILE\n"
	  "                        test receivers only: the CA their certificate is\n"
	  "                        checked against\n" },
	{ "bridge", true, "60",
	  "usage: spearka-bridge [-h] [--host HOST] [--port PORT]\n"
	  "                      [--root ROOT]\n"
	  "                      [--spearka-arg SPEARKA_ARG]\n"
	  "                      [--allow-arg ALLOW_ARG]\n"
	  "                      [--state-dir STATE_DIR]\n"
	  "                      [--allow-origin ALLOW_ORIGIN]\n"
	  "                      [--launcher LAUNCHER]\n"
	  "                      [--thinking {unrestricted,off,bounded}]\n"
	  "                      [--thinking-budget THINKING_BUDGET]\n"
	  "                      [--new-token]\n"
	  "                      [--event-group EVENT_GROUP]\n"
	  "                      [--event-callback-host EVENT_CALLBACK_HOST]\n"
	  "                      [--event-allow-private]\n"
	  "                      [--event-ca-file EVENT_CA_FILE]\n"
	  "\n"
	  "A SPEARKA session driven over MCP, for an assistant that\n"
	  "is not SPEARKA.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --host HOST\n"
	  "  --port PORT\n"
	  "  --root ROOT           a directory sessions may run in\n"
	  "                        (repeatable; default: the current\n"
	  "                        directory)\n"
	  "  --spearka-arg SPEARKA_ARG\n"
	  "                        a spearka-chat argument given to\n"
	  "                        every session\n"
	  "  --allow-arg ALLOW_ARG\n"
	  "                        a spearka-chat flag a client may\n"
	  "                        add (repeatable)\n"
	  "  --state-dir STATE_DIR\n"
	  "  --allow-origin ALLOW_ORIGIN\n"
	  "                        an Origin a request may carry\n"
	  "                        besides ChatGPT's (repeatable)\n"
	  "  --launcher LAUNCHER\n"
	  "  --thinking {unrestricted,off,bounded}\n"
	  "                        the thinking profile of every\n"
	  "                        session (default:\n"
	  "                        SPEARKA_THINKING, else\n"
	  "                        unrestricted)\n"
	  "  --thinking-budget THINKING_BUDGET\n"
	  "                        reasoning tokens per model call,\n"
	  "                        with --thinking bounded\n"
	  "  --new-token           replace the stored token\n"
	  "                        (invalidates the old URL)\n"
	  "  --event-group EVENT_GROUP\n"
	  "                        a supervision group whose turn\n"
	  "                        ends are offered as MCP events\n"
	  "                        (repeatable; also read from\n"
	  "                        <state>/bridge/event-groups)\n"
	  "  --event-callback-host EVENT_CALLBACK_HOST\n"
	  "                        a host webhook callbacks may go to\n"
	  "                        (repeatable; '.example.com' for\n"
	  "                        its subdomains; default: any\n"
	  "                        public host)\n"
	  "  --event-allow-private\n"
	  "                        test receivers only: allow\n"
	  "                        callbacks to private and loopback\n"
	  "                        addresses\n"
	  "  --event-ca-file EVENT_CA_FILE\n"
	  "                        test receivers only: the CA their\n"
	  "                        certificate is checked against\n" },
	{ "training", true, NULL,
	  "usage: spearka-training [-h]\n"
	  "                        {readiness,freeze,inspect-bundle,validate-bundle} ...\n"
	  "\n"
	  "Inspect readiness and freeze governed SPEARKA training bundles.\n"
	  "\n"
	  "positional arguments:\n"
	  "  {readiness,freeze,inspect-bundle,validate-bundle}\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n" },
	{ "runner", false, NULL,
	  "usage: test_args [-h]\n"
	  "                 [--configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}]\n"
	  "                 [--task TASKS] [--repetitions REPETITIONS] [--output OUTPUT]\n"
	  "                 [--real] [--smoke] [--timeout TIMEOUT]\n"
	  "                 [--acceptance-timeout ACCEPTANCE_TIMEOUT] [--resume]\n"
	  "                 [--report]\n" },
	{ "runner", true, NULL,
	  "usage: test_args [-h]\n"
	  "                 [--configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}]\n"
	  "                 [--task TASKS] [--repetitions REPETITIONS] [--output OUTPUT]\n"
	  "                 [--real] [--smoke] [--timeout TIMEOUT]\n"
	  "                 [--acceptance-timeout ACCEPTANCE_TIMEOUT] [--resume]\n"
	  "                 [--report]\n"
	  "\n"
	  "CLI runner for real local-model trials and deterministic manifest output. The\n"
	  "``--real`` path launches the normal ``spearka-chat`` CLI in an isolated\n"
	  "fixture. It therefore exercises the configured ModelBackend and security\n"
	  "boundary; it never imports a fake provider. ``--smoke`` only validates\n"
	  "fixture/manifest/report plumbing and is not a quality measurement.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}, --config {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}\n"
	  "  --task TASKS\n"
	  "  --repetitions REPETITIONS\n"
	  "  --output OUTPUT\n"
	  "  --real                run the normal local ModelBackend CLI\n"
	  "  --smoke               fixture/manifest smoke run; not a quality result\n"
	  "  --timeout TIMEOUT\n"
	  "  --acceptance-timeout ACCEPTANCE_TIMEOUT\n"
	  "                        seconds allowed for a task's acceptance tests\n"
	  "  --resume\n"
	  "  --report              aggregate an existing manifest in --output\n" },
	{ "runner", true, "132",
	  "usage: test_args [-h]\n"
	  "                 [--configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}]\n"
	  "                 [--task TASKS] [--repetitions REPETITIONS] [--output OUTPUT] [--real] [--smoke] [--timeout TIMEOUT]\n"
	  "                 [--acceptance-timeout ACCEPTANCE_TIMEOUT] [--resume] [--report]\n"
	  "\n"
	  "CLI runner for real local-model trials and deterministic manifest output. The ``--real`` path launches the normal ``spearka-chat``\n"
	  "CLI in an isolated fixture. It therefore exercises the configured ModelBackend and security boundary; it never imports a fake\n"
	  "provider. ``--smoke`` only validates fixture/manifest/report plumbing and is not a quality measurement.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --configuration {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}, --config {full,production-default,no-explorer,no-reviewer,no-planning,no-compaction,full-tools,no-memory,no-repair}\n"
	  "  --task TASKS\n"
	  "  --repetitions REPETITIONS\n"
	  "  --output OUTPUT\n"
	  "  --real                run the normal local ModelBackend CLI\n"
	  "  --smoke               fixture/manifest smoke run; not a quality result\n"
	  "  --timeout TIMEOUT\n"
	  "  --acceptance-timeout ACCEPTANCE_TIMEOUT\n"
	  "                        seconds allowed for a task's acceptance tests\n"
	  "  --resume\n"
	  "  --report              aggregate an existing manifest in --output\n" },
	{ "watch", true, NULL,
	  "usage: spearka-connect watch [-h] [--state-dir STATE_DIR] [--url URL]\n"
	  "                             [--interval INTERVAL] [--tail TAIL] [--once]\n"
	  "                             [session]\n"
	  "\n"
	  "Follow a SPEARKA session started from ChatGPT (read-only).\n"
	  "\n"
	  "positional arguments:\n"
	  "  session               a bridge session id; default: the newest running one,\n"
	  "                        waiting for one if none\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --state-dir STATE_DIR\n"
	  "  --url URL\n"
	  "  --interval INTERVAL   seconds between polls\n"
	  "  --tail TAIL           console characters shown from before the start (-1:\n"
	  "                        all)\n"
	  "  --once                print what is there, then stop\n" },
	{ "configure", true, NULL,
	  "usage: spearka-configure [-h] [--check] [--yes] [--private DIR] [--no-private]\n"
	  "                         [--state DIR] [--no-embed] [--output FILE]\n"
	  "\n"
	  "Write client/local.conf from what this machine has.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help     show this help message and exit\n"
	  "  --check        say whether local.conf still matches; write nothing\n"
	  "  --yes          replace a differing local.conf without asking\n"
	  "  --private DIR  the private tree (default: a sibling spearka-private/)\n"
	  "  --no-private   configure without a private tree\n"
	  "  --state DIR    session state directory (default: $HOME/.local/state/spearka)\n"
	  "  --no-embed     leave the embedding host out\n"
	  "  --output FILE\n" },
	{ "corpora", true, NULL,
	  "usage: test_args [-h] [--bake BAKE] [--restrict-registry]\n"
	  "                 [--inherit-registry INHERIT_REGISTRY]\n"
	  "                 out\n"
	  "\n"
	  "positional arguments:\n"
	  "  out\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --bake BAKE           comma-separated corpus names\n"
	  "  --restrict-registry   drop from the image registry every corpus that was\n"
	  "                        neither baked nor carried by the repository itself\n"
	  "  --inherit-registry INHERIT_REGISTRY\n"
	  "                        registry carried by the base image\n" },
	{ "preference", false, NULL,
	  "usage: spearka-training preference-export [-h] --source SOURCE --output OUTPUT\n"
	  "                                          [--profile {paired_dpo,unpaired_outcome}]\n"
	  "                                          [--train-percent TRAIN_PERCENT]\n"
	  "                                          [--validation-percent VALIDATION_PERCENT]\n"
	  "                                          [--test-percent TEST_PERCENT]\n"
	  "                                          [--max-approximate-tokens MAX_APPROXIMATE_TOKENS]\n"
	  "                                          [--project PROJECT]\n"
	  "                                          [--split {train,validation,test}]\n"
	  "                                          [--superseded-memory-id SUPERSEDED_MEMORY_ID]\n"
	  "                                          [--allow-external-web] [--dry-run]\n"
	  "                                          [--report-only] [--rebuild-index]\n" },
	{ "preference", false, "40",
	  "usage: spearka-training preference-export\n"
	  "       [-h] --source SOURCE --output\n"
	  "       OUTPUT\n"
	  "       [--profile {paired_dpo,unpaired_outcome}]\n"
	  "       [--train-percent TRAIN_PERCENT]\n"
	  "       [--validation-percent VALIDATION_PERCENT]\n"
	  "       [--test-percent TEST_PERCENT]\n"
	  "       [--max-approximate-tokens MAX_APPROXIMATE_TOKENS]\n"
	  "       [--project PROJECT]\n"
	  "       [--split {train,validation,test}]\n"
	  "       [--superseded-memory-id SUPERSEDED_MEMORY_ID]\n"
	  "       [--allow-external-web]\n"
	  "       [--dry-run] [--report-only]\n"
	  "       [--rebuild-index]\n" },
	{ "standards", true, NULL,
	  "usage: test_args [-h] --profile {public,reds,private} [--store STORE] out\n"
	  "\n"
	  "positional arguments:\n"
	  "  out                   directory to stage into (emptied first)\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --profile {public,reds,private}\n"
	  "  --store STORE         the normative store (default:\n"
	  "                        $SPEARKA_STATE_DIR/standards)\n" },
	{ "tool", false, NULL,
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n" },
	{ "tool", true, NULL,
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE] [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH] [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]] [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode] [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud] (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "\n"
	  "Exercise every argument form.\n"
	  "\n"
	  "  kept   as typed\n"
	  "\n"
	  "positional arguments:\n"
	  "  first\n"
	  "  offset\n"
	  "  rest\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  -v, --verbose         more output (repeatable)\n"
	  "  -q\n"
	  "  -x\n"
	  "  -o FILE, --output FILE\n"
	  "  --version             show program's version number and exit\n"
	  "  --color, --no-color   colour the output\n"
	  "  --level LEVEL         depth, 100% positive (default: 3)\n"
	  "  --pair LOW HIGH\n"
	  "  --maybe [MAYBE]\n"
	  "  --many [MANY ...]\n"
	  "  --some {1,2,3} [{1,2,3} ...]\n"
	  "  --tag TAG [TAG ...]\n"
	  "  --mode\n"
	  "  --flag-off\n"
	  "  --add N\n"
	  "  --remove N\n"
	  "\n"
	  "output control:\n"
	  "  How results are written.\n"
	  "\n"
	  "  --format {json,text}  one of json, text\n"
	  "  --quiet\n"
	  "  --loud\n"
	  "\n"
	  "See tool --version.\n" },
	{ "tool", true, "50",
	  "usage: tool [-h] [-v] [-q] [-x] [-o FILE]\n"
	  "            [--version] [--color | --no-color]\n"
	  "            [--level LEVEL] [--pair LOW HIGH]\n"
	  "            [--maybe [MAYBE]]\n"
	  "            [--many [MANY ...]]\n"
	  "            [--some {1,2,3} [{1,2,3} ...]]\n"
	  "            [--tag TAG [TAG ...]] [--mode]\n"
	  "            [--flag-off] [--format {json,text}]\n"
	  "            [--quiet | --loud]\n"
	  "            (--add N | --remove N)\n"
	  "            first [offset] ...\n"
	  "\n"
	  "Exercise every argument form.\n"
	  "\n"
	  "  kept   as typed\n"
	  "\n"
	  "positional arguments:\n"
	  "  first\n"
	  "  offset\n"
	  "  rest\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message\n"
	  "                        and exit\n"
	  "  -v, --verbose         more output (repeatable)\n"
	  "  -q\n"
	  "  -x\n"
	  "  -o FILE, --output FILE\n"
	  "  --version             show program's version\n"
	  "                        number and exit\n"
	  "  --color, --no-color   colour the output\n"
	  "  --level LEVEL         depth, 100% positive\n"
	  "                        (default: 3)\n"
	  "  --pair LOW HIGH\n"
	  "  --maybe [MAYBE]\n"
	  "  --many [MANY ...]\n"
	  "  --some {1,2,3} [{1,2,3} ...]\n"
	  "  --tag TAG [TAG ...]\n"
	  "  --mode\n"
	  "  --flag-off\n"
	  "  --add N\n"
	  "  --remove N\n"
	  "\n"
	  "output control:\n"
	  "  How results are written.\n"
	  "\n"
	  "  --format {json,text}  one of json, text\n"
	  "  --quiet\n"
	  "  --loud\n"
	  "\n"
	  "See tool --version.\n" },
	{ "vcs", true, NULL,
	  "usage: vcs [-h] [--repo REPO] [--jobs JOBS] COMMAND ...\n"
	  "\n"
	  "Track files.\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --repo REPO           repository root (default: .)\n"
	  "  --jobs JOBS, -j JOBS  parallel jobs (default: 2)\n"
	  "\n"
	  "commands:\n"
	  "  What to do.\n"
	  "\n"
	  "  COMMAND\n"
	  "    add (a)             stage files\n"
	  "    commit              record staged files\n" },
	{ "vcs", false, "30",
	  "usage: vcs [-h]\n"
	  "           [--repo REPO]\n"
	  "           [--jobs JOBS]\n"
	  "           COMMAND ...\n" },
	{ "strict", false, NULL,
	  "usage: strict [options] FILE...\n" },
	{ "strict", true, NULL,
	  "usage: strict [options] FILE...\n"
	  "\n"
	  "positional arguments:\n"
	  "  FILE\n"
	  "\n"
	  "options:\n"
	  "  --alpha ALPHA\n"
	  "  --alphabet ALPHABET\n"
	  "  -n NUMBER, --number NUMBER\n" },
	{ "words", true, NULL,
	  "usage: words [-h] [--long-option-name-number-one VALUE-OF-OPTION] [--x X]\n"
	  "             [--choice {a-b,c}] [--blank BLANK]\n"
	  "             pos [pos ...]\n"
	  "\n"
	  "A state-of-the-art, well-known tool -- with dashes--everywhere and a very-\n"
	  "long-hyphenated-compound-word-that-goes-on-and-on plus https://example.com/a/v\n"
	  "ery/long/path/that/cannot/be/broken/anywhere/at/all.html end. Caf\303\251 d\303\251j\303\240-vu\n"
	  "na\303\257ve \342\200\224 em dash; x86-64 e-mail 1-2-3 a-b: \346\227\245\346\234\254\350\252\236\343\201\256\343\203\206\343\202\255\343\202\271\343\203\210.\n"
	  "\n"
	  "positional arguments:\n"
	  "  pos                   well-known up-to-date foo--bar baz---qux values (+)\n"
	  "\n"
	  "options:\n"
	  "  -h, --help            show this help message and exit\n"
	  "  --long-option-name-number-one VALUE-OF-OPTION, -l VALUE-OF-OPTION\n"
	  "                        needs VALUE-OF-OPTION; default None of type None for\n"
	  "                        long_option_name_number_one in words\n"
	  "  --x X                 default: \303\251\n"
	  "  --choice {a-b,c}\n"
	  "  --blank BLANK         \n"
	  "\n"
	  "Second paragraph: Tabs and newlines collapse.\n" },
	{ "words", true, "34",
	  "usage: words [-h]\n"
	  "             [--long-option-name-number-one VALUE-OF-OPTION]\n"
	  "             [--x X]\n"
	  "             [--choice {a-b,c}]\n"
	  "             [--blank BLANK]\n"
	  "             pos [pos ...]\n"
	  "\n"
	  "A state-of-the-art, well-known\n"
	  "tool -- with dashes--everywhere\n"
	  "and a very-long-hyphenated-\n"
	  "compound-word-that-goes-on-and-\n"
	  "on plus https://example.com/a/ve\n"
	  "ry/long/path/that/cannot/be/brok\n"
	  "en/anywhere/at/all.html end.\n"
	  "Caf\303\251 d\303\251j\303\240-vu na\303\257ve \342\200\224 em dash;\n"
	  "x86-64 e-mail 1-2-3 a-b:\n"
	  "\346\227\245\346\234\254\350\252\236\343\201\256\343\203\206\343\202\255\343\202\271\343\203\210.\n"
	  "\n"
	  "positional arguments:\n"
	  "  pos       well-known up-to-\n"
	  "            date foo--bar baz---\n"
	  "            qux values (+)\n"
	  "\n"
	  "options:\n"
	  "  -h, --help\n"
	  "            show this help\n"
	  "            message and exit\n"
	  "  --long-option-name-number-one VALUE-OF-OPTION, -l VALUE-OF-OPTION\n"
	  "            needs VALUE-OF-\n"
	  "            OPTION; default None\n"
	  "            of type None for lon\n"
	  "            g_option_name_number\n"
	  "            _one in words\n"
	  "  --x X     default: \303\251\n"
	  "  --choice {a-b,c}\n"
	  "  --blank BLANK\n"
	  "\n"
	  "Second paragraph: Tabs and\n"
	  "newlines collapse.\n" },
	{ "raw", true, NULL,
	  "usage: raw [-h] [--mode MODE] target\n"
	  "\n"
	  "Line one\n"
	  "  line two\n"
	  "\n"
	  "after gaps\n"
	  "\n"
	  "positional arguments:\n"
	  "  target       one\n"
	  "               two\n"
	  "\n"
	  "options:\n"
	  "  -h, --help   show this help message and exit\n"
	  "  --mode MODE  first line\n"
	  "                 second line\n"
	  "               third\n" },
	{ "typed", true, NULL,
	  "usage: typed [-h] [--count int] float\n"
	  "\n"
	  "positional arguments:\n"
	  "  float\n"
	  "\n"
	  "options:\n"
	  "  -h, --help   show this help message and exit\n"
	  "  --count int  how many\n" },
	{ "mutex", true, NULL,
	  "usage: mutex [-h] [--a | --c [C]] --d [--e E | target]\n"
	  "\n"
	  "positional arguments:\n"
	  "  target\n"
	  "\n"
	  "options:\n"
	  "  -h, --help  show this help message and exit\n"
	  "  --a\n"
	  "  --c [C]\n"
	  "  --d\n"
	  "  --e E\n" },
};

/**
 * @brief The supervisor: a positional, flags, choices and long wrapped helps.
 *
 * @return The parser.
 */

static Args *supervisor_parser(void)
{
	Args *p = PARSER(
		.prog = "spearka-supervisor",
		.description = "Drive an operator-authored plan over a bridge-driven "
			       "SPEARKA session, one authorized item at a time.");

	ARG(p, "plan", .help = "the operator's plan JSON document");
	ARG(p, "--state-dir", .dflt = spv_str("/state"));
	ARG(p, "--url", .dflt = spv_str("http://127.0.0.1:8765/mcp"));
	ARG(p, "--interval", .dflt = spv_float(5.0), .type = &sp_args_type_float,
	    .help = "seconds between polls in --run");
	FLAG(p, "--step", .help = "advance the state machine by one transition, then stop");
	FLAG(p, "--run", .help = "run to done or blocked, with bounded polling");
	FLAG(p, "--status", .help = "print the persisted state and exit");
	FLAG(p, "--journal", .help = "print the step journal and exit");
	ARG(p, "--review", .choices = Args::choices("accept", "refuse", NULL),
	    .help = "the operator's verdict on the item awaiting review");
	ARG(p, "--reviewer", .dflt = spv_str("predicate"),
	    .choices = Args::choices("predicate", "local", "openai", NULL),
	    .help = "who judges a finished turn: the plan's own "
		    "predicate (default), the local model at "
		    "--api-base (SPEARKA_API_BASE), or the OpenAI "
		    "API with an operator-configured key "
		    "(SPEARKA_SUPERVISOR_OPENAI_API_KEY -- transmits "
		    "the selected evidence to OpenAI, separate "
		    "API usage); an unavailable review parks the "
		    "item for the operator");
	ARG(p, "--api-base",
	    .help = "the local OpenAI-compatible endpoint for "
		    "--reviewer local (default SPEARKA_API_BASE)");
	ARG(p, "--repair", .choices = Args::choices("local", "openai", NULL),
	    .help = "the bounded-recovery repair architect for "
		    "opt-in items (max_attempts > 1): 'local' "
		    "asks the operator's own loopback endpoint "
		    "(--api-base / SPEARKA_API_BASE, --model) for "
		    "one scoped corrective instruction per "
		    "eligible failure -- no credential, no cloud, "
		    "same explicit-model rules as --reviewer "
		    "local. 'openai' asks the explicitly "
		    "selected API provider "
		    "(SPEARKA_SUPERVISOR_OPENAI_API_KEY in the "
		    "controller's environment, model via --model "
		    "or SPEARKA_SUPERVISOR_OPENAI_MODEL; a minimal "
		    "redacted projection of the failed turn's "
		    "evidence is transmitted off the machine, "
		    "with separate API usage). Without it, or "
		    "for any item that did not opt in, no retry "
		    "is ever requested.");
	ARG(p, "--model",
	    .help = "the model the endpoint serves (--reviewer "
		    "local) or the model called against the API "
		    "(--reviewer openai: SPEARKA_SUPERVISOR_OPENAI_"
		    "MODEL when not given)");
	FLAG(p, "--stop", .help = "record an explicit operator stop");

	return p;
}

/**
 * @brief The bridge: repeatable options, one of them without a default list.
 *
 * @return The parser.
 */

static Args *bridge_parser(void)
{
	Args *p = PARSER(
		.prog = "spearka-bridge",
		.description = "A SPEARKA session driven over MCP, for an assistant that is not SPEARKA.");

	ARG(p, "--host", .dflt = spv_str("127.0.0.1"));
	ARG(p, "--port", .dflt = spv_int(8765), .type = &sp_args_type_int);
	LIST(p, "--root", .help = "a directory sessions may run in (repeatable; "
				  "default: the current directory)");
	LIST(p, "--spearka-arg", .help = "a spearka-chat argument given to every session");
	ARG(p, "--allow-arg", .action = SP_ARGS_APPEND,
	    .help = "a spearka-chat flag a client may add (repeatable)");
	ARG(p, "--state-dir", .dflt = spv_str("/app"));
	LIST(p, "--allow-origin", .help = "an Origin a request may carry besides ChatGPT's "
					  "(repeatable)");
	ARG(p, "--launcher", .dflt = spv_str("/app/spearka-chat.sh"));
	ARG(p, "--thinking", .choices = Args::choices("unrestricted", "off", "bounded", NULL),
	    .help = "the thinking profile of every session (default: "
		    "SPEARKA_THINKING, else unrestricted)");
	ARG(p, "--thinking-budget", .type = &sp_args_type_int,
	    .help = "reasoning tokens per model call, with --thinking bounded");
	FLAG(p, "--new-token", .help = "replace the stored token (invalidates the old URL)");
	LIST(p, "--event-group", .help = "a supervision group whose turn ends are offered "
					 "as MCP events (repeatable; also read from "
					 "<state>/bridge/event-groups)");
	LIST(p, "--event-callback-host", .help = "a host webhook callbacks may go to (repeatable; "
						 "'.example.com' for its subdomains; default: any "
						 "public host)");
	FLAG(p, "--event-allow-private", .help = "test receivers only: allow callbacks to private "
						 "and loopback addresses");
	ARG(p, "--event-ca-file", .help = "test receivers only: the CA their certificate is "
					  "checked against");

	return p;
}

/**
 * @brief The training front end: a required subcommand, each with its options.
 *
 * @return The parser.
 */

static Args *training_parser(void)
{
	static const char *const names[] = { "readiness", "freeze" };
	Args *p = PARSER(
		.prog = "spearka-training",
		.description = "Inspect readiness and freeze governed SPEARKA training bundles.");
	struct sp_args_arg *sub = Args::add_subparsers(
		p, SP_TEMP(struct sp_args_sub_opt, { .dest = "command", .required = true }));
	Args *item;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		item = Args::add_parser(sub, names[i], NULL);
		ARG(item, "--source", .required = true);
		LIST(item, "--include-project");
		LIST(item, "--exclude-project");
		LIST(item, "--holdout-group");
		ARG(item, "--train-percent", .dflt = spv_int(90), .type = &sp_args_type_int);
		ARG(item, "--validation-percent", .dflt = spv_int(5), .type = &sp_args_type_int);
		ARG(item, "--test-percent", .dflt = spv_int(5), .type = &sp_args_type_int);

		if (!strcmp(names[i], "freeze")) {
			ARG(item, "--output", .required = true);
			ARG(item, "--profile", .dflt = spv_str("qwen4_35b_a3b_sft"),
			    .choices = Args::choices("qwen4_35b_a3b_sft", NULL));
			item->add("--base-model", NULL);
			item->add("--tokenizer-path", NULL);
			FLAG(item, "--hardware-report");
			item->add("--target-hardware-json", NULL);
			FLAG(item, "--dry-run");
			FLAG(item, "--report-only");
		}
	}

	item = Args::add_parser(sub, "inspect-bundle", NULL);
	item->add("bundle", NULL);
	item = Args::add_parser(sub, "validate-bundle", NULL);
	item->add("bundle", NULL);
	item->add("--source", NULL);

	return p;
}

/**
 * @brief The benchmark runner: the program's own name, an option with two
 *        spellings and a dest of its own.
 *
 * @return The parser.
 */

static Args *runner_parser(void)
{
	Args *p = PARSER(
		.description =
			"CLI runner for real local-model trials and deterministic manifest output.\n"
			"\n"
			"The ``--real`` path launches the normal ``spearka-chat`` CLI in an isolated\n"
			"fixture.  It therefore exercises the configured ModelBackend and security\n"
			"boundary; it never imports a fake provider.  ``--smoke`` only validates\n"
			"fixture/manifest/report plumbing and is not a quality measurement.\n");

	ARG(p, "--configuration --config", .dflt = spv_str("full"),
	    .choices = Args::choices("full", "production-default", "no-explorer", "no-reviewer",
				       "no-planning", "no-compaction", "full-tools", "no-memory",
				       "no-repair", NULL));
	LIST(p, "--task", .dest = "tasks");
	ARG(p, "--repetitions", .dflt = spv_int(1), .type = &sp_args_type_int);
	ARG(p, "--output", .dflt_set = true);
	FLAG(p, "--real", .help = "run the normal local ModelBackend CLI");
	FLAG(p, "--smoke", .help = "fixture/manifest smoke run; not a quality result");
	ARG(p, "--timeout", .dflt = spv_int(180), .type = &sp_args_type_int);
	ARG(p, "--acceptance-timeout", .dflt = spv_int(60), .type = &sp_args_type_int,
	    .help = "seconds allowed for a task's acceptance tests");
	FLAG(p, "--resume");
	FLAG(p, "--report", .help = "aggregate an existing manifest in --output");

	return p;
}

/**
 * @brief The session watcher: an optional positional and a negative number.
 *
 * @return The parser.
 */

static Args *watch_parser(void)
{
	Args *p = PARSER(
		.prog = "spearka-connect watch",
		.description = "Follow a SPEARKA session started from ChatGPT (read-only).");

	ARG(p, "session", .nargs = SP_ARGS_NARGS_OPTIONAL,
	    .help = "a bridge session id; default: "
		    "the newest running one, waiting for one if none");
	ARG(p, "--state-dir", .dflt = spv_str("/state"));
	ARG(p, "--url", .dflt = spv_str("http://127.0.0.1:8765/mcp"));
	ARG(p, "--interval", .dflt = spv_float(1.0), .type = &sp_args_type_float,
	    .help = "seconds between polls");
	ARG(p, "--tail", .dflt = spv_int(4000), .type = &sp_args_type_int,
	    .help = "console characters shown from before the start (-1: all)");
	FLAG(p, "--once", .help = "print what is there, then stop");

	return p;
}

/**
 * @brief The machine configurator: named value placeholders.
 *
 * @return The parser.
 */

static Args *configure_parser(void)
{
	Args *p = PARSER(
		.prog = "spearka-configure",
		.description = "Write client/local.conf from what this machine has.");

	FLAG(p, "--check", .help = "say whether local.conf still matches; write nothing");
	FLAG(p, "--yes", .help = "replace a differing local.conf without asking");
	ARG(p, "--private", .help = "the private tree (default: a sibling spearka-private/)",
	    .metavar = "DIR");
	FLAG(p, "--no-private", .help = "configure without a private tree");
	ARG(p, "--state", .help = "session state directory (default: $HOME/.local/state/spearka)",
	    .metavar = "DIR");
	FLAG(p, "--no-embed", .help = "leave the embedding host out");
	ARG(p, "--output", .dflt = spv_str("/app/local.conf"), .metavar = "FILE");

	return p;
}

/**
 * @brief The corpus stager: a path-typed option.
 *
 * @return The parser.
 */

static Args *corpora_parser(void)
{
	Args *p = Args::create(NULL);

	ARG(p, "--bake", .dflt = spv_str(""), .help = "comma-separated corpus names");
	FLAG(p, "--restrict-registry",
	     .help = "drop from the image registry every corpus that was "
		     "neither baked nor carried by the repository itself");
	ARG(p, "--inherit-registry", .type = &sp_args_type_path,
	    .help = "registry carried by the base image");
	p->add("out", NULL);

	return p;
}

/**
 * @brief The preference exporter: required options and a repeatable choice.
 *
 * @return The parser.
 */

static Args *preference_parser(void)
{
	Args *p = PARSER(
		.prog = "spearka-training preference-export",
		.description = "Mine grounded preference data from canonical SPEARKA episodes.");

	ARG(p, "--source", .required = true);
	ARG(p, "--output", .required = true);
	ARG(p, "--profile", .dflt = spv_str("paired_dpo"),
	    .choices = Args::choices("paired_dpo", "unpaired_outcome", NULL));
	ARG(p, "--train-percent", .dflt = spv_int(90), .type = &sp_args_type_int);
	ARG(p, "--validation-percent", .dflt = spv_int(5), .type = &sp_args_type_int);
	ARG(p, "--test-percent", .dflt = spv_int(5), .type = &sp_args_type_int);
	ARG(p, "--max-approximate-tokens", .dflt = spv_int(32768), .type = &sp_args_type_int);
	LIST(p, "--project");
	LIST(p, "--split", .choices = Args::choices("train", "validation", "test", NULL));
	LIST(p, "--superseded-memory-id");
	FLAG(p, "--allow-external-web");
	FLAG(p, "--dry-run");
	FLAG(p, "--report-only");
	FLAG(p, "--rebuild-index");

	return p;
}

/**
 * @brief The standards stager: a required choice.
 *
 * @return The parser.
 */

static Args *standards_parser(void)
{
	Args *p = Args::create(NULL);

	ARG(p, "--profile", .choices = Args::choices("public", "reds", "private", NULL),
	    .required = true);
	ARG(p, "--store", .dflt_set = true,
	    .help = "the normative store (default: $SPEARKA_STATE_DIR/standards)");
	ARG(p, "out", .help = "directory to stage into (emptied first)");

	return p;
}

/**
 * @brief A conversion with its own error message: integers above zero.
 *
 * @param ctx   Unused.
 * @param text  The string.
 * @return The integer; NULL with a pending ValueError or ArgumentTypeError.
 */

static sp_val *positive(void *ctx, const char *text)
{
	int64_t value = sp_to_int(text);

	if (sp_err())
		return NULL;

	if (value <= 0)
		return static_cast<sp_val*>(sp_raise(&ArgumentTypeError, "%s is not positive", sp_repr(text)));

	return spv_int(value);
}

/**
 * @brief A made-up tool with the argument forms the programs above lack.
 *
 * @return The parser.
 */

static Args *tool_parser(void)
{
	static const struct sp_args_type positive_type = { "positive", positive, NULL };
	Args *p = PARSER(
		.prog = "tool",
		.description = "Exercise every argument form.\n\n  kept   as typed",
		.epilog = "See %(prog)s --version.",
		.formatter = SP_ARGS_FMT_RAW_DESCRIPTION);
	ArgsGroup *g, *m, *r;

	ARG(p, "-v --verbose", .action = SP_ARGS_COUNT, .dflt = spv_int(0),
	    .help = "more output (repeatable)");
	FLAG(p, "-q");
	FLAG(p, "-x");
	ARG(p, "-o --output", .metavar = "FILE");
	ARG(p, "--version", .action = SP_ARGS_VERSION, .version = "%(prog)s 1.2");
	ARG(p, "--color", .action = SP_ARGS_BOOLEAN_OPTIONAL, .help = "colour the output");
	ARG(p, "--level", .dflt = spv_str("3"), .type = &positive_type,
	    .help = "depth, 100%% positive (default: %(default)s)");
	ARG(p, "--pair", .nargs = 2, .type = &sp_args_type_float,
	    .metavar_tuple = Strv::of("LOW", "HIGH", NULL));
	ARG(p, "--maybe", .nargs = SP_ARGS_NARGS_OPTIONAL, .const_ = spv_str("yes"),
	    .dflt = spv_str("no"));
	ARG(p, "--many", .nargs = SP_ARGS_NARGS_ZERO_OR_MORE);
	ARG(p, "--some", .nargs = SP_ARGS_NARGS_ONE_OR_MORE, .type = &sp_args_type_int,
	    .choices = spv_list_of(3, spv_int(1), spv_int(2), spv_int(3)));
	ARG(p, "--tag", .action = SP_ARGS_EXTEND, .nargs = SP_ARGS_NARGS_ONE_OR_MORE,
	    .dflt = spv_list());
	ARG(p, "--mode", .action = SP_ARGS_STORE_CONST, .const_ = spv_str("fast"),
	    .dflt = spv_str("slow"));
	ARG(p, "--flag-off", .action = SP_ARGS_STORE_FALSE, .dest = "flag");
	ARG(p, "--hidden", .help = SP_ARGS_SUPPRESS);
	g = p->add_group("output control", "How results are written.");
	GARG(g, "--format", .dflt = spv_str("text"),
	     .choices = Args::choices("json", "text", NULL), .help = "one of %(choices)s");
	m = g->add_mutex(false);
	GARG(m, "--quiet", .action = SP_ARGS_STORE_TRUE);
	GARG(m, "--loud", .action = SP_ARGS_STORE_TRUE);
	r = p->add_mutex(true);
	GARG(r, "--add", .type = &sp_args_type_int, .metavar = "N");
	GARG(r, "--remove", .type = &sp_args_type_int, .metavar = "N");
	p->add("first", NULL);
	ARG(p, "offset", .nargs = SP_ARGS_NARGS_OPTIONAL, .dflt = spv_float(0.0),
	    .type = &sp_args_type_float);
	ARG(p, "rest", .nargs = SP_ARGS_NARGS_REMAINDER);

	return p;
}

/**
 * @brief A made-up tool with titled subcommands, aliases and a handler per
 *        subcommand, laid out with the defaults in the helps.
 *
 * @return The parser.
 */

static Args *vcs_parser(void)
{
	static int cmd_add, cmd_commit;
	Args *p = PARSER(.prog = "vcs", .description = "Track files.",
				   .formatter = SP_ARGS_FMT_DEFAULTS);
	struct sp_args_arg *sub;
	Args *a, *c, *log;

	ARG(p, "--repo", .dflt = spv_str("."), .help = "repository root");
	ARG(p, "--jobs -j", .dflt = spv_int(2), .type = &sp_args_type_int, .help = "parallel jobs");
	sub = Args::add_subparsers(p, SP_TEMP(struct sp_args_sub_opt, {
		.title = "commands", .description = "What to do.", .dest = "command",
		.metavar = "COMMAND" }));
	a = Args::add_parser(sub, "add", SP_TEMP(struct sp_args_parser_opt, {
		.help = "stage files", .aliases = Strv::of("a", NULL) }));
	ARG(a, "paths", .nargs = SP_ARGS_NARGS_ONE_OR_MORE);
	FLAG(a, "--force -f");
	a->set_default("func", spv_ptr(&cmd_add, "cmd_add"));
	c = Args::add_parser(sub, "commit", SP_TEMP(struct sp_args_parser_opt, {
		.description = "Record.", .help = "record staged files" }));
	ARG(c, "-m --message", .required = true);
	FLAG(c, "--amend");
	c->set_default("func", spv_ptr(&cmd_commit, "cmd_commit"));
	log = Args::add_parser(sub, "log", NULL);
	ARG(log, "-n", .dflt = spv_int(10), .type = &sp_args_type_int);
	ARG(log, "revs", .nargs = SP_ARGS_NARGS_ZERO_OR_MORE,
	    .dflt = spv_list_of(1, spv_str("HEAD")));

	return p;
}

/**
 * @brief A made-up tool that takes no abbreviation, has no help option, its
 *        own usage text, and raises instead of exiting.
 *
 * @return The parser.
 */

static Args *strict_parser(void)
{
	Args *p = PARSER(.prog = "strict", .usage = "%(prog)s [options] FILE...",
				   .no_help = true, .no_abbrev = true, .no_exit = true);

	ARG(p, "--alpha", .type = &sp_args_type_int);
	p->add("--alphabet", NULL);
	ARG(p, "files", .nargs = SP_ARGS_NARGS_ZERO_OR_MORE, .metavar = "FILE");
	ARG(p, "-n --number", .dflt = spv_int(-1), .type = &sp_args_type_int);

	return p;
}

/**
 * @brief A made-up tool whose texts wrap at hyphens, dashes, long words and
 *        characters outside ASCII, and reference their argument's properties.
 *
 * @return The parser.
 */

static Args *words_parser(void)
{
	Args *p = PARSER(
		.prog = "words",
		.description =
			"A state-of-the-art, well-known tool -- with dashes--everywhere and a "
			"very-long-hyphenated-compound-word-that-goes-on-and-on plus "
			"https://example.com/a/very/long/path/that/cannot/be/broken/anywhere/at/all.html "
			"end. Caf\303\251 d\303\251j\303\240-vu na\303\257ve \342\200\224 em dash; "
			"x86-64 e-mail 1-2-3 a-b: "
			"\346\227\245\346\234\254\350\252\236\343\201\256"
			"\343\203\206\343\202\255\343\202\271\343\203\210.",
		.epilog = "Second paragraph:\tTabs and\n newlines   collapse.");

	ARG(p, "--long-option-name-number-one -l", .help = "needs %(metavar)s; default %(default)r of type %(type)s for %(dest)s "
		    "in %(prog)s",
	    .metavar = "VALUE-OF-OPTION");
	ARG(p, "pos", .nargs = SP_ARGS_NARGS_ONE_OR_MORE, .type = &sp_args_type_int,
	    .help = "well-known up-to-date foo--bar baz---qux values (%(nargs)s)");
	ARG(p, "--x", .dflt = spv_str("\303\251"), .help = "default: %(default)s");
	ARG(p, "--choice", .choices = Args::choices("a-b", "c", NULL), .help = "");
	ARG(p, "--blank", .help = "   ");

	return p;
}

/**
 * @brief A made-up tool whose texts keep their own line breaks.
 *
 * @return The parser.
 */

static Args *raw_parser(void)
{
	Args *p = PARSER(.prog = "raw",
				   .description = "Line one\n  line two\n\n\n\nafter gaps",
				   .formatter = SP_ARGS_FMT_RAW_TEXT);

	ARG(p, "--mode", .help = "first line\n  second line\nthird");
	ARG(p, "target", .help = "one\ntwo");

	return p;
}

/**
 * @brief A made-up tool whose value placeholders are the names of the types.
 *
 * @return The parser.
 */

static Args *typed_parser(void)
{
	Args *p = PARSER(.prog = "typed", .formatter = SP_ARGS_FMT_METAVAR_TYPE);

	ARG(p, "--count", .type = &sp_args_type_int, .help = "how many");
	ARG(p, "ratio", .type = &sp_args_type_float);

	return p;
}

/**
 * @brief A made-up tool made of mutually exclusive groups: one with a hidden
 *        member, a required one, one mixing an option and a positional.
 *
 * @return The parser.
 */

static Args *mutex_parser(void)
{
	Args *p = PARSER(.prog = "mutex");
	ArgsGroup *g = p->add_mutex(false);

	GARG(g, "--a", .action = SP_ARGS_STORE_TRUE);
	GARG(g, "--b", .help = SP_ARGS_SUPPRESS);
	GARG(g, "--c", .nargs = SP_ARGS_NARGS_OPTIONAL);
	g = p->add_mutex(true);
	GARG(g, "--only", .help = SP_ARGS_SUPPRESS);
	GARG(g, "--d", .action = SP_ARGS_STORE_CONST, .const_ = spv_int(1));
	g = p->add_mutex(false);
	g->add("--e", NULL);
	GARG(g, "target", .nargs = SP_ARGS_NARGS_OPTIONAL);

	return p;
}

/**
 * @brief Builds a fresh parser by the name the case tables use.
 *
 * @param name  The parser's name.
 * @return The parser; NULL for an unknown name.
 */

static Args *make_parser(const char *name)
{
	static const struct {
		const char *name;
		Args *(*make)(void);
	} parsers[] = {
		{ "supervisor", supervisor_parser }, { "bridge", bridge_parser },
		{ "training", training_parser },     { "runner", runner_parser },
		{ "watch", watch_parser },           { "configure", configure_parser },
		{ "corpora", corpora_parser },       { "preference", preference_parser },
		{ "standards", standards_parser },   { "tool", tool_parser },
		{ "vcs", vcs_parser },               { "strict", strict_parser },
		{ "words", words_parser },           { "raw", raw_parser },
		{ "typed", typed_parser },           { "mutex", mutex_parser },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(parsers); i++) {
		if (!strcmp(parsers[i].name, name))
			return parsers[i].make();
	}

	return NULL;
}

/**
 * @brief Points a standard stream at an anonymous file.
 *
 * @param stream  stdout or stderr.
 * @param saved   Receives a duplicate of the stream's descriptor.
 * @return Descriptor of the file collecting the output.
 */

static int capture_begin(FILE *stream, int *saved)
{
	int fd = memfd_create("capture", 0);

	fflush(stream);
	*saved = dup(fileno(stream));
	dup2(fd, fileno(stream));

	return fd;
}

/**
 * @brief Puts a captured stream back and returns what it received.
 *
 * @param stream  stdout or stderr.
 * @param fd      The descriptor capture_begin() returned.
 * @param saved   The duplicate capture_begin() made.
 * @return The captured text.
 */

static char *capture_end(FILE *stream, int fd, int saved)
{
	Buf *buf = Buf::create();
	char chunk[4096];
	ssize_t n;

	fflush(stream);
	dup2(saved, fileno(stream));
	close(saved);
	lseek(fd, 0, SEEK_SET);

	while ((n = read(fd, chunk, sizeof(chunk))) > 0)
		buf->addn(chunk, (size_t)n);

	close(fd);

	return sp_strdup(buf->str());
}

/**
 * @brief A namespace as JSON with sorted keys, handlers shown by their name.
 *
 * @param ns  The namespace.
 * @return The JSON text.
 */

static char *ns_json(const sp_val *ns)
{
	sp_val *copy = spv_copy(ns), *value;
	const char *key;

	SPV_DICT_FOREACH(ns, key, value) {
		if (spv_kind(value) == SPV_PTR)
			spv_set_str(copy, key, value->tag);
	}

	return sp_json_dumps_ex(copy, SP_JSON_SORT_KEYS, -1);
}

/**
 * @brief Every command line: namespace, exit status, stdout and stderr.
 */

static void test_parse(void)
{
	const struct parse_case *c;
	Strv *extras;
	int out_fd, err_fd, out_saved, err_saved, status;
	char *out, *err, *got;
	Args *p;
	sp_val *ns;
	size_t i;

	setenv("COLUMNS", "80", 1);

	for (i = 0; i < SP_ARRAY_LEN(parse_cases); i++) {
		c = &parse_cases[i];
		p = make_parser(c->parser);
		extras = NULL;
		got = NULL;
		status = -1;
		out_fd = capture_begin(stdout, &out_saved);
		err_fd = capture_begin(stderr, &err_saved);

		if (c->known)
			ns = p->parse_known(spv_to_strv(sp_json_loads(c->argv)), &extras);
		else
			ns = p->parse(spv_to_strv(sp_json_loads(c->argv)));

		if (ns) {
			got = ns_json(ns);
		} else if (sp_err_is(&ArgumentError)) {
			status = -2;
			got = sp_strdup(sp_err_msg());
			sp_err_clear();
		} else {
			status = Args::exit_code();
		}

		out = capture_end(stdout, out_fd, out_saved);
		err = capture_end(stderr, err_fd, err_saved);

		if (status != c->status || !sp_streq(got, c->ns) || !sp_streq(out, c->out) ||
		    !sp_streq(err, c->err))
			fprintf(stderr, "case %zu: %s %s\n", i, c->parser, c->argv);

		SP_EXPECT(!sp_err());
		SP_EXPECT_INT(status, c->status);
		SP_EXPECT_STR(got, c->ns);
		SP_EXPECT_STR(extras ? sp_json_dumps(spv_from_strv(extras)) : NULL, c->extras);
		SP_EXPECT_STR(out, c->out);
		SP_EXPECT_STR(err, c->err);
		sp_err_clear();
	}

	unsetenv("COLUMNS");
}

/**
 * @brief Usage and help texts, byte for byte, at several terminal widths.
 */

static void test_texts(void)
{
	const struct text_case *c;
	Args *p;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(text_cases); i++) {
		c = &text_cases[i];
		setenv("COLUMNS", c->columns ? c->columns : "80", 1);
		p = make_parser(c->parser);
		SP_EXPECT_STR(c->help ? p->format_help() : p->format_usage(), c->text);
	}

	unsetenv("COLUMNS");
}

/**
 * @brief The typed readers of a namespace.
 */

static void test_getters(void)
{
	Args *p = vcs_parser();
	sp_val *ns = p->parse(Strv::of("-j", "4", "add", "a.c", "b.c", NULL));

	SP_EXPECT(ns && !sp_err());
	SP_EXPECT_STR(Args::get_str(ns, "command"), "add");
	SP_EXPECT_STR(Args::get_str(ns, "repo"), ".");
	SP_EXPECT_INT(Args::get_int(ns, "jobs", 0), 4);
	SP_EXPECT(!Args::get_bool(ns, "force"));
	SP_EXPECT_STR(sp_join(",", Args::get_strv(ns, "paths")), "a.c,b.c");
	SP_EXPECT(Args::has(ns, "func") && !Args::has(ns, "message"));
	SP_EXPECT(Args::get_strv(ns, "repo") == NULL);
	SP_EXPECT(Args::get_float(ns, "jobs", 0) == 4.0);

	ns = watch_parser()->parse(Strv::create());
	SP_EXPECT(Args::has(ns, "session") && Args::get(ns, "session") == NULL);
	SP_EXPECT(Args::get_str(ns, "session") == NULL);
	SP_EXPECT(Args::get_float(ns, "interval", 0) == 1.0);
}

/**
 * @brief An error reported by the program after parsing, and wrong declarations.
 */

static void test_errors(void)
{
	Args *p = watch_parser();
	int fd, saved;
	char *err;

	setenv("COLUMNS", "80", 1);
	fd = capture_begin(stderr, &saved);
	SP_EXPECT(p->error("a session id is %s", "letters and digits") == NULL);
	err = capture_end(stderr, fd, saved);
	SP_EXPECT(sp_err_is(&SystemExit));
	SP_EXPECT_INT(Args::exit_code(), 2);
	SP_EXPECT(!sp_err());
	SP_EXPECT_STR(err,
		      "usage: spearka-connect watch [-h] [--state-dir STATE_DIR] [--url URL]\n"
		      "                             [--interval INTERVAL] [--tail TAIL] [--once]\n"
		      "                             [session]\n"
		      "spearka-connect watch: error: a session id is letters and digits\n");
	unsetenv("COLUMNS");

	SP_EXPECT(p->add("--once", NULL) == NULL);
	SP_EXPECT(sp_err_is(&ArgumentError));
	SP_EXPECT_STR(sp_err_msg(), "argument --once: conflicting option string: --once");
	sp_err_clear();
	SP_EXPECT(p->parse(Strv::create()) == NULL && sp_err_is(&ArgumentError));
	sp_err_clear();

	p = Args::create(NULL);
	SP_EXPECT(ARG(p, "--level", .const_ = spv_int(1)) == NULL);
	SP_EXPECT_STR(sp_err_format(), "ValueError: nargs must be '?' to supply const");
	sp_err_clear();

	p = Args::create(NULL);
	SP_EXPECT(GARG(p->add_mutex(false), "--must", .required = true) == NULL);
	SP_EXPECT_STR(sp_err_format(), "ValueError: mutually exclusive arguments must be optional");
	sp_err_clear();

	SP_EXPECT_INT(Args::exit_code(), 1);
	sp_raise_with(&SystemExit, spv_int(3), "%s", "");
	SP_EXPECT_INT(Args::exit_code(), 3);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();

	/* The expected texts name the program test_args, whatever the build calls it. */

	program_invocation_short_name = (char*)"test_args";
	SP_RUN(test_parse);
	SP_RUN(test_texts);
	SP_RUN(test_getters);
	SP_RUN(test_errors);

	return sp_test_report();
}
