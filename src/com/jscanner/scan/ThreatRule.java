package com.jscanner.scan;

import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/**
 * A rule that flags invocations of methods declared by a class.
 *
 * @param owner The internal name of the class (e.g. java/lang/Runtime)
 * @param methods The method names to flag; empty means every method of the class
 */
public record ThreatRule(String owner, Set<String> methods) {

	/**
	 * Normalizes the rule.
	 */
	public ThreatRule {
		if (owner == null || owner.isBlank())
			throw new IllegalArgumentException("A threat rule needs an owner class");
		owner = ClassFiles.internalName(owner);
		Set<String> cleaned = new LinkedHashSet<>();
		if (methods != null)
			for (String method : methods)
				if (method != null && !method.isBlank() && !method.equals("*"))
					cleaned.add(method.trim());
		methods = Collections.unmodifiableSet(cleaned);
	}

	/**
	 * Creates a rule.
	 *
	 * @param owner The class name
	 *
	 * @param methods The method names (none means every method)
	 *
	 * @return The rule
	 */
	public static ThreatRule of(String owner, List<String> methods) {
		return new ThreatRule(owner, methods == null ? Set.of() : new LinkedHashSet<>(methods));
	}

	/**
	 * Checks whether the rule applies to every method of the owner.
	 *
	 * @return true if every method is flagged
	 */
	public boolean anyMethod() {
		return methods.isEmpty();
	}

	/**
	 * Checks whether the rule flags a method name.
	 *
	 * @param method The method name
	 *
	 * @return true if the method is flagged
	 */
	public boolean matches(String method) {
		return anyMethod() || methods.contains(method);
	}

}
