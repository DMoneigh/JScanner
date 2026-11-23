package com.jscanner.scan;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * The result of scanning an archive.
 *
 * @param archive The scanned archive
 * @param profiles The ids of the profiles that were applied
 * @param risk The heuristic risk assessment
 * @param stats Scan statistics
 * @param categories Findings grouped by threat category (most severe first)
 * @param indicators Archive-level indicators
 * @param durationMs The scan duration in milliseconds
 */
public record ScanReport(LoadedArchive.Summary archive, List<String> profiles, Risk risk, Stats stats,
		List<Category> categories, List<Indicator> indicators, long durationMs) {

	/**
	 * A heuristic risk assessment.
	 *
	 * @param score 0 (nothing found) to 100
	 * @param level clean, low, medium, high or critical
	 */
	public record Risk(int score, String level) {}

	/**
	 * Scan statistics.
	 *
	 * @param classes The number of classes scanned
	 * @param methods The number of methods scanned
	 * @param instructions The number of bytecode instructions inspected
	 * @param findings The number of matching call sites
	 * @param apis The number of distinct flagged APIs
	 * @param failedClasses The number of classes that could not be parsed
	 */
	public record Stats(int classes, int methods, long instructions, int findings, int apis, int failedClasses) {}

	/**
	 * Findings for one threat category.
	 *
	 * @param id The profile id
	 * @param name The display name
	 * @param severity The severity
	 * @param description The description
	 * @param findings The number of matching call sites
	 * @param apis The flagged APIs
	 */
	public record Category(String id, String name, Severity severity, String description, int findings, List<Api> apis) {}

	/**
	 * A flagged API (or string fragment) and where it is used.
	 *
	 * @param owner The internal name of the class that declares the API, or "" for a string fragment
	 * @param name The method name, the string fragment, or "*" for class-name string references
	 * @param count The number of call sites
	 * @param kinds How the API is referenced (call, method-reference, bootstrap, method-handle, string)
	 * @param calledVia Subclasses through which the API is invoked
	 * @param locations The call sites (capped)
	 * @param truncated true if more call sites exist than are listed
	 */
	public record Api(String owner, String name, int count, List<String> kinds, List<String> calledVia,
			List<Location> locations, boolean truncated) {}

	/**
	 * A call site.
	 *
	 * @param path The archive entry of the class
	 * @param className The internal name of the calling class
	 * @param method The calling method name
	 * @param methodDesc The calling method descriptor
	 * @param line The source line number, or -1 if unknown
	 * @param insn The instruction index within the calling method
	 * @param kind How the API is referenced
	 * @param calledAs The owner used at the call site when it differs from the declaring class
	 * @param targetDesc The descriptor of the referenced method, or the matching string constant
	 */
	public record Location(String path, String className, String method, String methodDesc, int line, int insn,
			String kind, String calledAs, String targetDesc) {}

	/**
	 * Gets the findings in the original JScanner format: flagged classes and the methods used.
	 *
	 * @return The flagged classes and their used methods
	 */
	public Map<String, List<String>> legacyFindings() {
		Map<String, Set<String>> found = new LinkedHashMap<>();
		for (Category category : categories) {
			if (category.id().equals(ThreatScanner.STRING_CATEGORY_ID)) continue;
			for (Api api : category.apis())
				if (!api.owner().isEmpty())
					found.computeIfAbsent(api.owner(), key -> new LinkedHashSet<>()).add(api.name());
		}
		Map<String, List<String>> legacy = new LinkedHashMap<>();
		found.forEach((owner, methods) -> legacy.put(owner, new ArrayList<>(methods)));
		return legacy;
	}

	/**
	 * Renders a plain-text report for the command line and desktop UI.
	 *
	 * @return The plain-text report
	 */
	public String toText() {
		StringBuilder text = new StringBuilder();
		text.append("JScanner report: ").append(archive.name()).append('\n');
		text.append("SHA-256: ").append(archive.sha256()).append('\n');
		text.append(String.format(Locale.ROOT, "Risk: %s (%d/100) - %d findings in %d categories, %d classes scanned in %d ms%n",
				risk.level().toUpperCase(Locale.ROOT), risk.score(), stats.findings(), categories.size(), stats.classes(), durationMs));
		for (Category category : categories) {
			text.append('\n').append('[').append(category.severity().label().toUpperCase(Locale.ROOT)).append("] ")
					.append(category.name()).append(" (").append(category.findings()).append(")\n");
			for (Api api : category.apis()) {
				if (api.owner().isEmpty()) text.append("  \"").append(api.name()).append('"');
				else text.append("  ").append(ClassFiles.dottedName(api.owner()));
				if (!api.owner().isEmpty() && !api.name().equals("*")) text.append('#').append(api.name());
				text.append("  x").append(api.count()).append('\n');
				int shown = 0;
				for (Location location : api.locations()) {
					if (++shown > 5) {
						text.append("      ... ").append(api.count() - 5).append(" more\n");
						break;
					}
					text.append("      ").append(ClassFiles.dottedName(location.className())).append('.').append(location.method());
					if (location.line() > 0) text.append(" line ").append(location.line());
					if (!location.kind().equals(ThreatScanner.KIND_CALL)) text.append(" [").append(location.kind()).append(']');
					if (!location.path().equals(location.className() + ".class"))
						text.append(" in ").append(location.path());
					text.append('\n');
				}
			}
		}
		if (!indicators.isEmpty()) {
			text.append("\nIndicators:\n");
			for (Indicator indicator : indicators) {
				text.append("  [").append(indicator.severity().label().toUpperCase(Locale.ROOT)).append("] ").append(indicator.title());
				if (indicator.count() > 1) text.append(" (").append(indicator.count()).append(')');
				if (!indicator.examples().isEmpty()) text.append(" - ").append(indicator.examples().get(0));
				text.append('\n');
			}
		}
		if (categories.isEmpty() && indicators.isEmpty()) text.append("\nNo threats found.\n");
		return text.toString();
	}

}
