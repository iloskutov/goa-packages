/*
 * \brief  The attribution of a database whose data a report carries
 * \date   2026-12-19
 *
 * A database under a license that asks for credit (OpenCellID: CC BY-SA
 * 4.0, "in every response containing OpenCellID data") has an attribution
 * node, which every report that used its data carries along:
 *
 *   + attribution | text: Cell tower data from OpenCellID, licensed under CC BY-SA 4.0.
 *                 | source: https://opencellid.org
 *                 | license: https://creativecommons.org/licenses/by-sa/4.0/
 *                 | changes: <how we changed the data, if we did>
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__LOCATION__ATTRIBUTION_H_
#define _INCLUDE__LOCATION__ATTRIBUTION_H_

#include <base/node.h>
#include <util/string.h>

namespace Location { struct Attribution; }


struct Location::Attribution
{
	using Text = Genode::String<160>;

	Text text { }, source { }, license { }, changes { };

	bool valid() const { return text.length() > 1; }

	static Attribution from_node(Genode::Node const &n)
	{
		return { n.attribute_value("text",    Text()),
		         n.attribute_value("source",  Text()),
		         n.attribute_value("license", Text()),
		         n.attribute_value("changes", Text()) };
	}

	/* the attribution of the first 'attribution' sub node of 'n', if any */
	static Attribution of(Genode::Node const &n)
	{
		Attribution a { };
		n.with_optional_sub_node("attribution", [&] (Genode::Node const &sub) {
			a = from_node(sub); });
		return a;
	}

	void generate(Genode::Generator &g) const
	{
		if (!valid()) return;
		g.node("attribution", [&] {
			g.attribute("text", text);
			if (source.length()  > 1) g.attribute("source",  source);
			if (license.length() > 1) g.attribute("license", license);
			if (changes.length() > 1) g.attribute("changes", changes);
		});
	}
};

#endif /* _INCLUDE__LOCATION__ATTRIBUTION_H_ */
