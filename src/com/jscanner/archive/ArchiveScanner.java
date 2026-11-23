package com.jscanner.archive;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.file.Path;
import java.util.List;
import java.util.Map;

import com.google.gson.Gson;
import com.jscanner.scan.ArchiveLoader;
import com.jscanner.scan.LoadedArchive;
import com.jscanner.scan.ScanReport;
import com.jscanner.scan.ThreatProfile;
import com.jscanner.scan.ThreatProfiles;
import com.jscanner.scan.ThreatScanner;

/**
 * Scans archives for malicious bytecode instructions.
 * 
 * <p>This is a thin facade over {@link ThreatScanner}, which also inspects invokedynamic call sites,
 * method handles, calls made through subclasses, nested archives and class names hidden in strings.</p>
 * 
 * @author Desmond Jackson
 */
public class ArchiveScanner {

	/**
	 * The archive to scan.
	 */
	private final LoadedArchive archive;

	/**
	 * Creates a new archive scanner.
	 * 
	 * @param archive The archive to scan
	 */
	public ArchiveScanner(LoadedArchive archive) {
		this.archive = archive;
	}

	/**
	 * Creates a new archive scanner for a class file or jar file opened by the legacy archive model.
	 * 
	 * @param archive The archive to scan
	 */
	public ArchiveScanner(Archive archive) {
		try {
			this.archive = ArchiveLoader.load(Path.of(archive.getName()));
		} catch (IOException e) {
			throw new UncheckedIOException(e);
		}
	}

	/**
	 * Scans the archive for the specified class map of threats.
	 * 
	 * @param threats A map of threatening classes and their methods (an empty list matches every method)
	 * 
	 * @return The threats found in the archive in JSON format
	 */
	public String scan(Map<String, List<String>> threats) {
		ScanReport report = ThreatScanner.scan(archive, List.of(ThreatProfile.custom(threats)));
		return new Gson().toJson(report.legacyFindings());
	}

	/**
	 * Scans the archive with threat profiles.
	 * 
	 * @param profiles The threat profiles to apply, or an empty list for all built-in profiles
	 * 
	 * @return The scan report
	 */
	public ScanReport report(List<ThreatProfile> profiles) {
		return ThreatScanner.scan(archive, profiles.isEmpty() ? ThreatProfiles.all() : profiles);
	}

}
