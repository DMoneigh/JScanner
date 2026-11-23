package com.jscanner.scan;

import java.time.Instant;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;

/**
 * A class file or archive that has been loaded into memory for scanning.
 */
public final class LoadedArchive {

	/**
	 * The manifest of a jar.
	 *
	 * @param mainClass The Main-Class attribute
	 * @param attributes The main attributes
	 * @param signed true if the jar carries signature files
	 */
	public record ManifestInfo(String mainClass, Map<String, String> attributes, boolean signed) {}

	/**
	 * A JSON-friendly summary of the archive.
	 */
	public record Summary(String id, String name, String type, long size, String sha256, int classCount,
			int resourceCount, int entryCount, long classBytes, List<String> nestedArchives,
			Map<String, Integer> javaVersions, ManifestInfo manifest, List<Indicator> indicators,
			List<String> errors, int errorCount, long loadMillis, String loadedAt) {}

	private final String id = UUID.randomUUID().toString();

	private final Instant loadedAt = Instant.now();

	private final String name;

	private final String type;

	private final long size;

	private final String sha256;

	private final List<ClassEntry> classes;

	private final Map<String, ClassEntry> byPath = new LinkedHashMap<>();

	private final Map<String, ClassEntry> byName = new LinkedHashMap<>();

	private final int resourceCount;

	private final int entryCount;

	private final List<String> nestedArchives;

	private final Map<String, Integer> javaVersions;

	private final ManifestInfo manifest;

	private final List<Indicator> indicators;

	private final List<String> errors;

	private final int errorCount;

	private final long loadMillis;

	private final long classBytes;

	LoadedArchive(String name, String type, long size, String sha256, List<ClassEntry> classes, int resourceCount,
			int entryCount, List<String> nestedArchives, Map<String, Integer> javaVersions, ManifestInfo manifest,
			List<Indicator> indicators, List<String> errors, int errorCount, long loadMillis) {
		this.name = name;
		this.type = type;
		this.size = size;
		this.sha256 = sha256;
		this.classes = List.copyOf(classes);
		this.resourceCount = resourceCount;
		this.entryCount = entryCount;
		this.nestedArchives = List.copyOf(nestedArchives);
		this.javaVersions = Collections.unmodifiableMap(new LinkedHashMap<>(javaVersions));
		this.manifest = manifest;
		this.indicators = List.copyOf(indicators);
		this.errors = List.copyOf(errors);
		this.errorCount = errorCount;
		this.loadMillis = loadMillis;
		long total = 0;
		for (ClassEntry entry : this.classes) {
			byPath.putIfAbsent(entry.path(), entry);
			byName.putIfAbsent(entry.name(), entry);
			total += entry.bytes().length;
		}
		this.classBytes = total;
	}

	/**
	 * Gets the unique id of this loaded archive.
	 *
	 * @return The id
	 */
	public String id() {
		return id;
	}

	/**
	 * Gets the file name.
	 *
	 * @return The file name
	 */
	public String name() {
		return name;
	}

	/**
	 * Gets the classes found in the archive (including nested archives).
	 *
	 * @return The classes
	 */
	public List<ClassEntry> classes() {
		return classes;
	}

	/**
	 * Finds a class by entry path.
	 *
	 * @param path The entry path
	 *
	 * @return null if no class has the path
	 */
	public ClassEntry classAt(String path) {
		return byPath.get(path);
	}

	/**
	 * Gets the classes keyed by internal name (first occurrence wins).
	 *
	 * @return The classes keyed by internal name
	 */
	public Map<String, ClassEntry> classesByName() {
		return Collections.unmodifiableMap(byName);
	}

	/**
	 * Gets the archive indicators.
	 *
	 * @return The indicators
	 */
	public List<Indicator> indicators() {
		return indicators;
	}

	/**
	 * Gets the approximate memory held by this archive.
	 *
	 * @return The size of the retained class bytes
	 */
	public long retainedBytes() {
		return classBytes;
	}

	/**
	 * Gets a JSON-friendly summary.
	 *
	 * @return The summary
	 */
	public Summary summary() {
		return new Summary(id, name, type, size, sha256, classes.size(), resourceCount, entryCount, classBytes,
				nestedArchives, javaVersions, manifest, indicators, errors, errorCount, loadMillis, loadedAt.toString());
	}

}
