/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Human approval attaches to a provision, never to the unit that carried it.
 *
 * One extracted unit of the bound standard carries a Permission, an
 * Observation and a Rule that share a section and an ordinal. A reviewer who
 * approved the Rule approved one of those three. Keying approval on the
 * parent source id, or on the bare label both would render, silently
 * approves the other two.
 *
 * So an approval names (section, kind, ordinal), and is checked against the
 * provision text as extracted today. Re-extraction can change what a
 * provision says; an approval whose text has moved underneath it is stale,
 * and saying so is the whole point of recording the hash.
 *
 * Nothing here approves anything: it reports a status.
 *
 * An identity is one of the provision identity module's keys, carried as a
 * SPV_PTR tagged with the name of its struct: "provision_key",
 * "table_row_key" or "scope_preamble_key".
 */

#ifndef HARNESS_SAFEGUARDS_APPROVAL_BINDING_H
#define HARNESS_SAFEGUARDS_APPROVAL_BINDING_H

#include <common/sp.h>

class Approval;
class ProvisionRecord;

/**
 * @brief The provision is present and unchanged.
 */

#define APPROVAL_BINDING_HUMAN_APPROVED "HUMAN_APPROVED"

/**
 * @brief The provision is present, but its text no longer hashes the same.
 */

#define APPROVAL_BINDING_STALE_APPROVAL "STALE_APPROVAL"

/**
 * @brief The approved provision is not in the store as keyed.
 */

#define APPROVAL_BINDING_EXTRACTION_MISMATCH "EXTRACTION_MISMATCH"

/**
 * @brief No approval on record.
 */

#define APPROVAL_BINDING_UNREVIEWED "UNREVIEWED"

/**
 * @brief Several declarations carry the printed label and the approval picks none.
 */

#define APPROVAL_BINDING_AMBIGUOUS_INSTANCE "AMBIGUOUS_INSTANCE"

/**
 * @brief One approval with the identity it names, for sorting.
 */

class Approval {
public:
	sp_val *key;          /**< identity, as Approval::binding_key_of() gives it */
	const char *printed;  /**< what the identity prints as */
	const sp_val *entry;  /**< the approval record */

	/**
	 * @brief The evidence key an approval record names.
	 *
	 * Structural evidence first: a table row is identified by its table and its
	 * own number, a scope block by its section and a local discriminator.
	 * Neither is reduced to a provision key. An ordinal written as a phrase
	 * keeps its trailing number.
	 *
	 * @param entry  One approval record; its "identity" dict names the provision.
	 * @return The identity; NULL with a pending error on failure.
	 * @exception KeyError when a table row's identity has no "row".
	 * @exception ValueError when the row is not a number.
	 * @exception TypeError when the row is neither a number nor text.
	 * @exception AttributeError when the record or its identity is not a dict.
	 */

	static sp_val *binding_key_of(const sp_val *entry);

	/**
	 * @brief Reads the approvals of a file, keyed by identity not by unit.
	 *
	 * @param path  JSON document holding an "approvals" list.
	 * @return The approvals, see Approval::binding_load_document(); NULL with a
	 *         pending error on failure.
	 * @exception OSError when the file cannot be read.
	 * @exception JSONDecodeError when the file is not JSON.
	 * @exception KeyError, ValueError, TypeError, AttributeError as
	 *            Approval::binding_key_of() and Approval::binding_load_document().
	 */

	static Map *binding_load(const char *path);

	/**
	 * @brief The approvals of a document already read, keyed by identity not by unit.
	 *
	 * Two records naming the same identity leave the later one, at the place of
	 * the first. The map's keys are this module's own full text of an identity,
	 * which two identities never share; look an identity up with
	 * Approval::binding_status_of() and read the map by its values.
	 *
	 * @param document  Dict holding an "approvals" list; none when it is absent.
	 * @return Identity -> approval record (`sp_val *`), in the order of the
	 *         document; NULL with a pending error on failure.
	 * @exception AttributeError when the document is not a dict.
	 * @exception KeyError, ValueError, TypeError, AttributeError as
	 *            Approval::binding_key_of().
	 */

	static Map *binding_load_document(const sp_val *document);

	/**
	 * @brief The single declaration an approval names.
	 *
	 * A printed label may name several declarations, so an approval recorded
	 * against the label alone is not enough: the provenance and the text hash
	 * must pick exactly one. More than one match is reported, never chosen.
	 *
	 * @param entry           The approval record.
	 * @param key             The identity it names.
	 * @param ledger_records  Vector of ProvisionRecord * to pick from.
	 * @return The record, or NULL, with no error, when none or several match.
	 */

	static const ProvisionRecord *binding_instance_for(const sp_val *entry,
								   const sp_val *key,
								   const Vec *ledger_records);

	/**
	 * @brief Checks each approval against the provisions as extracted now.
	 *
	 * The provisions come either as a store keyed by identity, where an
	 * approval's provision is the one filed under its identity, or as a plain
	 * ledger, where it is the single declaration the approval picks. Exactly one
	 * of the two is given.
	 *
	 * @param approvals  What Approval::binding_load() returned.
	 * @param records    Printed key -> ProvisionRecord *, from the live
	 *                   store; NULL when a ledger is given.
	 * @param ledger     Vector of ProvisionRecord *; NULL when a store
	 *                   is given.
	 * @return A list with one dict per approval, in the order of their printed
	 *         keys: "provision", "instance_id" (None when no record was found),
	 *         "expected_source_id", "status" and "detail". NULL with a pending
	 *         error on failure.
	 * @exception KeyError, ValueError, TypeError, AttributeError as
	 *            Approval::binding_key_of().
	 */

	static sp_val *binding_verify(const Map *approvals, const Map *records,
				      const Vec *ledger);

	/**
	 * @brief One provision's status. Never inferred from a neighbour.
	 *
	 * @param key        Identity of the provision.
	 * @param approvals  What Approval::binding_load() returned.
	 * @param records    As Approval::binding_verify().
	 * @param ledger     As Approval::binding_verify().
	 * @return One of the APPROVAL_BINDING_ statuses, UNREVIEWED when no approval
	 *         names the identity; NULL with a pending error on failure.
	 * @exception KeyError, ValueError, TypeError, AttributeError as
	 *            Approval::binding_key_of().
	 */

	static const char *binding_status_of(const sp_val *key, const Map *approvals,
					     const Map *records,
					     const Vec *ledger);
};

#endif
