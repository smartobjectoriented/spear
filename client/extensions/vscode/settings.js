// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch

'use strict';

/**
 * A setting of the extension. One made before 0.7, when it was spear.<name>,
 * still counts until spearka.<name> is set.
 */

function setting(vscode, name)
{
	const present = vscode.workspace.getConfiguration('spearka');

	for (const section of [present, vscode.workspace.getConfiguration('spear')]) {
		const found = (section.inspect && section.inspect(name)) || {};

		for (const value of [found.workspaceFolderValue, found.workspaceValue,
				     found.globalValue]) {
			if (value !== undefined)
				return value;
		}
	}

	return present.get(name);
}

module.exports = { setting };
