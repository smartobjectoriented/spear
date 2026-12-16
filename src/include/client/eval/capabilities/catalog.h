/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A synthetic catalog of external capabilities, and labelled discovery cases.
 *
 * Fifty tools across ten kinds of external system, each declared the way an
 * MCP server would: a name, a description, an input schema. The first ten
 * hold the answer to every case, so the 10-, 25- and 50-tool families are
 * nested and a larger one only adds distractors. Invented systems; nothing
 * here is real.
 */

#ifndef EVAL_CAPABILITIES_CATALOG_H
#define EVAL_CAPABILITIES_CATALOG_H

#include <common/sp.h>

class Catalog;

/**
 * @brief JSON schema type of a text parameter.
 */

#define CATALOG_STR "string"

/**
 * @brief JSON schema type of a whole-number parameter.
 */

#define CATALOG_INT "integer"

/**
 * @brief One discovery case: a request and the tool that serves it.
 */

struct catalog_case {
	const char *question; /**< What the model is asked to do. */
	const char *target;   /**< Name of the tool it should pick, one of the first ten. */
};

/**
 * @brief A synthetic catalog of external capabilities, and labelled discovery cases.
 */

class Catalog {
public:
	/**
	 * @brief Gives the fifty tool declarations, the ten every case is answered from first.
	 *
	 * Built and checked on first use: fifty tools, fifty distinct names, and
	 * every case's target among the first ten.
	 *
	 * @return The shared list of dicts {"name", "description", "inputSchema"},
	 *         the schema being an object schema with "properties" and
	 *         "required"; not to be modified.
	 */

	static const sp_val *tools(void);

	/**
	 * @brief Gives the labelled discovery cases.
	 *
	 * @return The shared table (struct catalog_case *); not to be modified.
	 */

	static const Vec *cases(void);
};

#endif
