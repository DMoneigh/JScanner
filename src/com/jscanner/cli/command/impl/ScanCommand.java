package com.jscanner.cli.command.impl;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import com.google.gson.GsonBuilder;
import com.jscanner.archive.ArchiveScanner;
import com.jscanner.cli.command.Command;
import com.jscanner.scan.ArchiveLoader;
import com.jscanner.scan.LoadedArchive;
import com.jscanner.scan.ScanReport;
import com.jscanner.scan.ThreatProfiles;

/**
 * The "scan" command.
 * 
 * @author Desmond Jackson
 */
public class ScanCommand extends Command {

	/**
	 * Creates a new "scan" command instance.
	 */
	public ScanCommand() {
		super("scan");
	}

	@Override
	public boolean execute(String... arguments) {
		if (arguments.length == 0) return false;
		Path path = Path.of(arguments[0]);
		if (!Files.isRegularFile(path)) {
			System.out.println("File not found: " + arguments[0]);
			return false;
		}
		List<String> options = Arrays.asList(arguments).subList(1, arguments.length);
		boolean legacy = options.stream().anyMatch(option -> !option.startsWith("--") && option.contains("/"));
		LoadedArchive archive;
		try {
			archive = ArchiveLoader.load(path);
		} catch (IOException e) {
			System.out.println("Could not read " + arguments[0] + ": " + e.getMessage());
			return true;
		}
		ArchiveScanner scanner = new ArchiveScanner(archive);
		if (legacy) {
			System.out.println(scanner.scan(getClasses(options)));
			return true;
		}
		List<String> profiles = new ArrayList<String>();
		boolean json = false;
		for (int i = 0; i < options.size(); i++) {
			String option = options.get(i);
			if (option.equals("--json")) {
				json = true;
			} else if (option.equals("--profiles") && i + 1 < options.size()) {
				for (String id : options.get(++i).split(","))
					if (!id.isBlank()) profiles.add(id.trim());
			} else {
				return false;
			}
		}
		ScanReport report = scanner.report(ThreatProfiles.resolve(profiles));
		System.out.println(json ? new GsonBuilder().setPrettyPrinting().disableHtmlEscaping().create().toJson(report)
				: report.toText());
		return true;
	}

	/**
	 * Gets the classes and their children methods from the arguments.
	 * 
	 * @param arguments The arguments after the archive path
	 * 
	 * @return The classes and their children methods from the arguments
	 */
	private Map<String, List<String>> getClasses(List<String> arguments) {
		Map<String, List<String>> classes = new LinkedHashMap<String, List<String>>();
		List<String> methods = null;
		for (String argument : arguments) {
			if (argument.contains("/")) {
				methods = new ArrayList<String>();
				classes.put(argument, methods);
			} else if (methods != null)
				methods.add(argument);
		}
		return classes;
	}

	@Override
	public String getUsage() {
		return "scan <archive path> [--profiles <id,id,...>] [--json]"
				+ " | scan <archive path> <package/class name> <method names>...";
	}

	@Override
	public String getHelp() {
		return "scans a class file or archive with threat profiles (see \"profiles\") or for specific class and method calls";
	}

}
