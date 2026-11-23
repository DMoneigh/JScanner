package com.jscanner.scan;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * Resolves super types of classes found in a scanned archive or in the Java runtime, so calls made
 * through subclasses (e.g. {@code this.defineClass(...)} inside a custom class loader) are recognized.
 */
final class TypeHierarchy {

	private static final int MAX_SUPERTYPES = 128;

	private final Map<String, ClassEntry> archiveTypes;

	private final RuntimeIndex runtime;

	private final Map<String, List<String>> cache = new HashMap<>();

	TypeHierarchy(Map<String, ClassEntry> archiveTypes, RuntimeIndex runtime) {
		this.archiveTypes = archiveTypes;
		this.runtime = runtime;
	}

	/**
	 * Gets every proper super type (classes first, then interfaces, nearest first).
	 *
	 * @param type The internal class name
	 *
	 * @return The super types
	 */
	List<String> supertypes(String type) {
		List<String> cached = cache.get(type);
		if (cached != null) return cached;
		Set<String> seen = new LinkedHashSet<>();
		ArrayDeque<String> queue = new ArrayDeque<>(directSupertypes(type));
		while (!queue.isEmpty() && seen.size() < MAX_SUPERTYPES) {
			String next = queue.poll();
			if (!next.equals(type) && seen.add(next)) queue.addAll(directSupertypes(next));
		}
		List<String> result = List.copyOf(seen);
		cache.put(type, result);
		return result;
	}

	/**
	 * Checks whether a type declares a method with the specified name.
	 *
	 * @param type The internal class name
	 *
	 * @param method The method name
	 *
	 * @return true if the method is declared
	 */
	boolean declares(String type, String method) {
		ClassEntry entry = archiveTypes.get(type);
		if (entry != null) return entry.declaresName(method);
		RuntimeIndex.RuntimeClass runtimeClass = runtime.find(type);
		return runtimeClass != null && runtimeClass.declares(method);
	}

	private List<String> directSupertypes(String type) {
		List<String> supertypes = new ArrayList<>();
		ClassEntry entry = archiveTypes.get(type);
		if (entry != null) {
			if (entry.superName() != null) supertypes.add(entry.superName());
			supertypes.addAll(entry.interfaces());
			return supertypes;
		}
		if (type.startsWith("[")) return supertypes;
		RuntimeIndex.RuntimeClass runtimeClass = runtime.find(type);
		if (runtimeClass != null) {
			if (runtimeClass.superName() != null) supertypes.add(runtimeClass.superName());
			supertypes.addAll(runtimeClass.interfaces());
		}
		return supertypes;
	}

}
