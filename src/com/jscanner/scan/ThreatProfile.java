package com.jscanner.scan;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * A named group of threat rules (for example "Process execution").
 *
 * @param id The stable identifier
 * @param name The display name
 * @param severity The severity of a match
 * @param description What a match indicates
 * @param rules The API rules
 * @param strings Case-insensitive fragments matched against string constants (paths, URLs, commands)
 */
public record ThreatProfile(String id, String name, Severity severity, String description, List<ThreatRule> rules,
		List<String> strings) {

	/**
	 * The identifier used for user-defined rules.
	 */
	public static final String CUSTOM_ID = "custom";

	/**
	 * Normalizes the profile.
	 */
	public ThreatProfile {
		severity = severity == null ? Severity.MEDIUM : severity;
		description = description == null ? "" : description;
		rules = rules == null ? List.of() : List.copyOf(rules);
		strings = strings == null ? List.of() : strings.stream().filter(s -> s != null && !s.isBlank()).toList();
	}

	/**
	 * Creates a profile from user-selected classes and methods.
	 *
	 * @param threats A map of class names and their method names (empty list means every method)
	 *
	 * @return The custom profile
	 */
	public static ThreatProfile custom(Map<String, List<String>> threats) {
		List<ThreatRule> rules = new ArrayList<>();
		for (Map.Entry<String, List<String>> entry : threats.entrySet())
			if (entry.getKey() != null && !entry.getKey().isBlank())
				rules.add(ThreatRule.of(entry.getKey(), entry.getValue()));
		return custom(rules);
	}

	/**
	 * Creates a profile from user-defined rules.
	 *
	 * @param rules The rules
	 *
	 * @return The custom profile
	 */
	public static ThreatProfile custom(List<ThreatRule> rules) {
		return custom(rules, List.of());
	}

	/**
	 * Creates a profile from user-defined rules and string fragments.
	 *
	 * @param rules The rules
	 *
	 * @param strings The string fragments
	 *
	 * @return The custom profile
	 */
	public static ThreatProfile custom(List<ThreatRule> rules, List<String> strings) {
		return new ThreatProfile(CUSTOM_ID, "Custom rules", Severity.MEDIUM,
				"Classes, methods and strings you selected manually.", rules, strings);
	}

}
