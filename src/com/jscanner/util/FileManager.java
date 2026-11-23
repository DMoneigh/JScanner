package com.jscanner.util;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import com.jscanner.scan.RuntimeIndex;

/**
 * Manages the files of JScanner.
 * 
 * @author Desmond Jackson
 */
public class FileManager {
	
	/**
	 * All necessary directories.
	 */
	private static final Map<String, File> DIRECTORIES = new HashMap<String, File>();
	
	static {
		DIRECTORIES.put("home", getDirectory(""));
	}
	
	/**
	 * Gets a directory by name.
	 * 
	 * @param name The name of the directory
	 * 
	 * @return A directory by name
	 */
	private static File getDirectory(String name) {
		return new File(System.getProperty("user.home") + "/JScanner/" + name);
	}
	
	/**
	 * Creates all necessary directories.
	 */
	public static void createDirectories() {
		for (File directory : DIRECTORIES.values())
			directory.mkdirs();
	}
	
	/**
	 * Gets the Java runtime's classes and their children methods. The classes are read from the
	 * runtime image (jrt:/), which replaced rt.jar in Java 9.
	 * 
	 * @return The Java runtime's classes and their children methods
	 */
	public static Map<String, List<String>> getRuntimeClasses() {
		return RuntimeIndex.get().asMap();
	}
	
	/**
	 * Gets the contents of a resource.
	 * 
	 * @param file The resource
	 * 
	 * @return The contents of the resource
	 */
	public static String contents(String file) {
		try (InputStream in = FileManager.class.getResourceAsStream(file)) {
			if (in != null) return new String(in.readAllBytes(), StandardCharsets.UTF_8);
		} catch (IOException e) {
			e.printStackTrace();
		}
		return "";
	}
	
	/**
	 * Gets the lines from a file.
	 * 
	 * @param file The file
	 * 
	 * @return null if lines could not be read
	 */
	public static List<String> lines(String file) {
		try {
			return Files.readAllLines(Path.of(file), Charset.defaultCharset());
		} catch (IOException | RuntimeException e) {
			System.out.println("Could not read " + file + ": " + e.getMessage());
		}
		return null;
	}
	
}
