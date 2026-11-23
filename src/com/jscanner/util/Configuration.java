package com.jscanner.util;

import java.io.IOException;
import java.io.InputStream;
import java.util.HashSet;
import java.util.Locale;
import java.util.Properties;
import java.util.Set;

/**
 * The configuration.
 * 
 * @author Desmond Jackson
 */
public class Configuration {

	/**
	 * The default port that the web server runs on.
	 */
	public static final int DEFAULT_WEB_SERVER_PORT = 4545;

	/**
	 * The port that the web server runs on.
	 */
	public static int WEB_SERVER_PORT = DEFAULT_WEB_SERVER_PORT;

	/**
	 * The address that the web server binds to. Loopback (IPv4 and IPv6) by default so scanned files never leave
	 * the machine.
	 */
	public static String WEB_SERVER_HOST = "localhost";

	/**
	 * The maximum size of an uploaded archive in bytes (JSCANNER_MAX_UPLOAD_MB, default 512 MB).
	 */
	public static long MAX_UPLOAD_BYTES = megabytes(System.getenv("JSCANNER_MAX_UPLOAD_MB"), 512);

	/**
	 * The maximum number of archives kept in memory by the web server.
	 */
	public static int MAX_STORED_ARCHIVES = 16;

	/**
	 * The maximum number of class bytes kept in memory by the web server (JSCANNER_STORE_MB, default 1024 MB).
	 */
	public static long MAX_STORED_BYTES = megabytes(System.getenv("JSCANNER_STORE_MB"), 1024);

	/**
	 * The maximum size of a file sent to the legacy "/scan" endpoint, which has to be held in memory as base64.
	 */
	public static long MAX_LEGACY_SCAN_BYTES = Math.min(MAX_UPLOAD_BYTES, 64L * 1024 * 1024);

	/**
	 * Extra host names accepted by a loopback-bound web server (JSCANNER_ALLOWED_HOSTS, comma separated, "*" for
	 * any). Loopback names and IP addresses are always accepted; other names are rejected to block DNS rebinding.
	 */
	public static Set<String> ALLOWED_HOSTS = hosts(System.getenv("JSCANNER_ALLOWED_HOSTS"));

	/**
	 * Build information (versions of JScanner and its libraries).
	 */
	private static final Properties BUILD = new Properties();

	static {
		try (InputStream in = Configuration.class.getResourceAsStream("/com/jscanner/jscanner.properties")) {
			if (in != null) BUILD.load(in);
		} catch (IOException e) {
			e.printStackTrace();
		}
	}

	/**
	 * Gets the JScanner version.
	 * 
	 * @return The JScanner version
	 */
	public static String version() {
		return build("version", "dev");
	}

	/**
	 * Gets the ObjectWeb ASM version JScanner was built with.
	 * 
	 * @return The ASM version
	 */
	public static String asmVersion() {
		return build("asm.version", "unknown");
	}

	/**
	 * Gets the Java release JScanner was compiled for.
	 * 
	 * @return The Java release
	 */
	public static String javaRelease() {
		return build("java.release", "25");
	}

	private static String build(String key, String fallback) {
		String value = BUILD.getProperty(key);
		return value == null || value.startsWith("${") ? fallback : value;
	}

	private static long megabytes(String value, long fallback) {
		try {
			if (value != null && !value.isBlank()) return Math.max(1, Long.parseLong(value.trim())) * 1024 * 1024;
		} catch (NumberFormatException e) {
			System.err.println("Ignoring invalid size: " + value);
		}
		return fallback * 1024 * 1024;
	}

	private static Set<String> hosts(String value) {
		Set<String> hosts = new HashSet<>();
		if (value != null)
			for (String host : value.split(","))
				if (!host.isBlank()) hosts.add(host.trim().toLowerCase(Locale.ROOT));
		return Set.copyOf(hosts);
	}

}
