// SPDX-FileCopyrightText: 2026 Sam Windell
// SPDX-License-Identifier: MIT

import React from 'react';
import data from '@site/static/generated-data.json';

// Lists the preferences of a group, or those used in a section, from preference_descriptors.cpp.
export default function PreferenceList({ group, section, namesOnly = false }) {
    const preferences = section ? data[`${section}-preferences`] : data.preferences.filter((p) => p.group === group);
    if (!preferences?.length) throw new Error(`No preferences for ${section ?? group}`);

    return (
        <ul>
            {preferences.map((p) => (
                <li key={p.key}>
                    <strong>
                        <code>{p.key}</code>
                    </strong>{' '}
                    — {p.description}
                    {!namesOnly && (
                        <>
                            <br />
                            <em>Value:</em> {p.value}. <em>Default:</em>{' '}
                            {p.default_value !== undefined ? <code>{p.default_value}</code> : p.default_description}.
                            {p.multiple_values && ' Can be used more than once.'}
                        </>
                    )}
                </li>
            ))}
        </ul>
    );
}
