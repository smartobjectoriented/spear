/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks the reading of correction overlays and their application. */

#include <common/sp_test.h>

#include <client/context/metadata_overlay.h>
#include <client/normative/provision_identity.h>

/**
 * @brief Checks loading an overlay.
 */

static void test_overlay(void)
{
	ProvisionKey *key = ProvisionKey::create("5.1", "Rule", spv_int(2));
	ProvisionRecord *record = ProvisionRecord::create(key);
	Map *overlay;
	char *doc;

	record->text = "The x shall y.";
	record->modality = "SHALL";
	record->content_type = "INFORMATIVE";
	SP_EXPECT_STR(record->text_sha256(),
		      "b92fa3b716f69ffb981e3a4f67d805d405044bbbb4c79d2ce72efd46086c73b2");
	doc = sp_fmt(
		"{\"corrections\": ["
		"{\"identity\": {\"section\": \"5.1\", \"kind\": \"Rule\", \"ordinal\": 2}, "
		"\"field\": \"content_type\", \"value\": \"REQUIREMENT\", \"reviewer\": \"ana\", "
		"\"provision_text_sha256\": \"%s\"}, "
		"{\"identity\": {\"section\": \"5.1\", \"kind\": \"Rule\", \"ordinal\": 2}, "
		"\"field\": \"modality\", \"value\": \"MAY\", \"reviewer\": \"bob\", "
		"\"provision_text_sha256\": \"%s\"}, "
		"{\"identity\": {\"section\": \"9\", \"kind\": \"Note\"}, "
		"\"field\": \"content_type\", \"value\": \"X\", \"reviewer\": \"cy\"}, "
		"{\"identity\": {\"section\": \"5.1\", \"kind\": \"Rule\", \"ordinal\": 2}, "
		"\"field\": \"text\", \"value\": \"no\"}]}",
		record->text_sha256(), sp_repeat("0", 64));
	overlay = metadata_overlay_load(sp_json_loads(doc));
	SP_EXPECT_INT(overlay->len, 2);
	SP_EXPECT_INT(((Vec *)overlay->get("Rule 5.1-2"))->len, 2);
}

/**
 * @brief Checks that a null list of corrections reads as an empty overlay.
 */

static void test_null_corrections(void)
{
	Map *overlay = metadata_overlay_load(sp_json_loads("{\"corrections\": null}"));

	SP_EXPECT(overlay != NULL);
	SP_EXPECT(!sp_err());
	SP_EXPECT_INT(overlay ? (int64_t)overlay->len : -1, 0);
	SP_EXPECT_INT(metadata_overlay_load(NULL)->len, 0);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_overlay);
	SP_RUN(test_null_corrections);

	return sp_test_report();
}
