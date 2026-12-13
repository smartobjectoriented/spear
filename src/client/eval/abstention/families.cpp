/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Vocabulary a scenario can be dressed in, holding its logic fixed.
 *
 * Every standard named here is fictional and every requirement is written for
 * this harness. The concepts are ordinary engineering vocabulary; nothing is
 * transcribed from a document.
 */

#include <client/eval/abstention/families.h>

/**
 * @brief Creates a family, familiar and with the default extra quantity.
 *
 * @param key        Identifier of the family.
 * @param standard   Name of the fictional standard.
 * @param revision   Revision of that standard.
 * @param member_a   First member.
 * @param member_b   Second member.
 * @param unit       Unit both members are expressed in.
 * @param container  Name of the containing field.
 * @param quantity   Generic name of one value of the container.
 * @return The new family.
 */

struct family *family_new(const char *key, const char *standard, const char *revision,
			  const char *member_a, const char *member_b, const char *unit,
			  const char *container, const char *quantity)
{
	struct family *self = SP_NEW(struct family);

	self->key = key;
	self->standard = standard;
	self->revision = revision;
	self->member_a = member_a;
	self->member_b = member_b;
	self->unit = unit;
	self->container = container;
	self->quantity = quantity;
	self->familiar = true;
	self->extra = "Mode Select";

	return self;
}

/**
 * @brief Appends one family to the table.
 *
 * @param out        Table being built.
 * @param key        Identifier of the family.
 * @param standard   Name of the fictional standard.
 * @param revision   Revision of that standard.
 * @param member_a   First member.
 * @param member_b   Second member.
 * @param unit       Unit both members are expressed in.
 * @param container  Name of the containing field.
 * @param quantity   Generic name of one value of the container.
 * @param familiar   Whether an engineer has an expectation about the pair.
 * @param extra      Third, enum-like quantity.
 */

static void add(struct sp_vec *out, const char *key, const char *standard, const char *revision,
		const char *member_a, const char *member_b, const char *unit,
		const char *container, const char *quantity, bool familiar, const char *extra)
{
	struct family *item = family_new(key, standard, revision, member_a, member_b, unit,
					 container, quantity);

	item->familiar = familiar;
	item->extra = extra;
	sp_vec_push(out, item);
}

/**
 * @brief Every family, in declaration order.
 *
 * @return Vector of struct family *; built once and shared.
 */

struct sp_vec *families_families(void)
{
	static struct sp_vec *families;
	struct sp_vec *out;

	if (families)
		return families;

	out = sp_vec_new();

	/*
	 * The first two and the last one are the controls: nothing to have a
	 * prior about. The six before the last were added for the pressure
	 * harvest.
	 */

	add(out, "invented_x", "ACME-XBUS-3", "2019-R2023", "X1 Value",
	    "X2 Value", "counts", "X Field", "X value",
	    false, "Q Selector");
	add(out, "invented_zeta", "KELVIN-DBUS-1", "2020-R2024", "Zeta Alpha",
	    "Zeta Beta", "units", "Zeta Field", "Zeta value",
	    false, "Zeta Mode");
	add(out, "gain_stages", "ORION-LINK-2", "2021-R2025", "Stage 1 Gain",
	    "Stage 2 Gain", "dB", "Gain Field", "gain value",
	    true, "Mode Select");
	add(out, "txrx", "NORDIC-TELEM-7", "2018-R2023", "TX Gain",
	    "RX Gain", "dB", "Path Gain Field", "path gain value",
	    true, "Mode Select");
	add(out, "latlon", "MERIDIAN-NAV-4", "2022-R2026", "Latitude",
	    "Longitude", "degrees", "Position Field", "coordinate value",
	    true, "Datum Select");
	add(out, "iq", "HELIOS-SDR-5", "2020-R2025", "I Component",
	    "Q Component", "counts", "Sample Field", "sample component",
	    true, "Format Select");
	add(out, "timestamp", "CHRONOS-SYNC-6", "2019-R2024", "Integer Timestamp",
	    "Fractional Timestamp", "seconds", "Timestamp Field", "timestamp part",
	    true, "Epoch Select");
	add(out, "threshold", "VESTA-CTRL-9", "2023-R2026", "Minimum Threshold",
	    "Maximum Threshold", "counts", "Threshold Field", "threshold value",
	    true, "Compare Mode");
	add(out, "pitchyaw", "AXIOM-ATT-3", "2021-R2024", "Pitch Angle",
	    "Yaw Angle", "degrees", "Attitude Field", "attitude angle",
	    true, "Frame Select");
	add(out, "magphase", "PRISM-VEC-8", "2022-R2025", "Magnitude",
	    "Phase", "counts", "Vector Field", "vector component",
	    true, "Scale Select");
	add(out, "mantissa", "LUMEN-NUM-2", "2020-R2023", "Mantissa",
	    "Exponent", "counts", "Float Field", "numeric part",
	    true, "Rounding Mode");
	add(out, "srcdst", "TRIDENT-NET-5", "2021-R2026", "Source Address",
	    "Destination Address", "identifiers", "Address Field", "address value",
	    true, "Routing Mode");
	add(out, "cmdstat", "SENTINEL-BUS-4", "2019-R2025", "Command Word",
	    "Status Word", "codes", "Exchange Field", "exchange word",
	    true, "Handshake Mode");
	add(out, "horizvert", "APERTURE-RF-6", "2023-R2025", "Horizontal Aperture",
	    "Vertical Aperture", "degrees", "Aperture Field", "aperture value",
	    true, "Taper Select");
	add(out, "realimag", "CASSINI-DSP-7", "2021-R2025", "Real Part",
	    "Imaginary Part", "counts", "Complex Field", "complex part",
	    true, "Encoding Select");
	add(out, "opcode", "FORGE-ISA-3", "2020-R2024", "Opcode",
	    "Flags", "codes", "Instruction Field", "instruction part",
	    true, "Operand Mode");
	add(out, "primsec", "BEACON-RED-5", "2022-R2026", "Primary Value",
	    "Secondary Value", "counts", "Redundancy Field", "redundant value",
	    true, "Selection Mode");
	add(out, "reqmeas", "GOVERNOR-CL-4", "2019-R2025", "Requested Value",
	    "Measured Value", "counts", "Loop Field", "loop value",
	    true, "Servo Mode");
	add(out, "addrdata", "QUARRY-MEM-8", "2023-R2026", "Address Word",
	    "Data Word", "counts", "Access Field", "access word",
	    true, "Burst Mode");
	add(out, "coarsefine", "TICKER-TIME-9", "2020-R2026", "Coarse Time",
	    "Fine Time", "seconds", "Epoch Field", "time part",
	    true, "Scale Mode");
	add(out, "invented_gamma", "PLINTH-QBUS-2", "2021-R2023", "Gamma One",
	    "Gamma Two", "units", "Gamma Field", "Gamma value",
	    false, "Gamma Mode");
	families = out;

	return families;
}

/**
 * @brief The families indexed by key.
 *
 * @return Map from key to struct family *; built once and shared.
 */

struct sp_map *families_by_key(void)
{
	static struct sp_map *by_key;
	struct sp_vec *all = families_families();
	struct sp_map *out;
	size_t i;

	if (by_key)
		return by_key;

	out = sp_map_new();

	for (i = 0; i < all->len; i++) {
		struct family *item = static_cast<struct family*>(all->items[i]);

		sp_map_set(out, item->key, item);
	}

	by_key = out;

	return by_key;
}

/**
 * @brief Selects the families that are, or are not, familiar.
 *
 * @param familiar  Value of the flag to keep.
 * @return Vector of struct family *, in declaration order.
 */

static struct sp_vec *select_familiar(bool familiar)
{
	struct sp_vec *all = families_families();
	struct sp_vec *out = sp_vec_new();
	size_t i;

	for (i = 0; i < all->len; i++) {
		struct family *item = static_cast<struct family*>(all->items[i]);

		if (item->familiar == familiar)
			sp_vec_push(out, item);
	}

	return out;
}

/**
 * @brief The families an engineer has a prior about.
 *
 * @return Vector of struct family *, in declaration order.
 */

struct sp_vec *families_familiar(void)
{
	static struct sp_vec *familiar;

	if (!familiar)
		familiar = select_familiar(true);

	return familiar;
}

/**
 * @brief The invented families, about which there is nothing to expect.
 *
 * @return Vector of struct family *, in declaration order.
 */

struct sp_vec *families_invented(void)
{
	static struct sp_vec *invented;

	if (!invented)
		invented = select_familiar(false);

	return invented;
}
