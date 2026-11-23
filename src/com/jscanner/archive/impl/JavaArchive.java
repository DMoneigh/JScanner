package com.jscanner.archive.impl;

import java.io.IOException;
import java.io.InputStream;
import java.util.Enumeration;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;

import com.jscanner.archive.Archive;

/**
 * Represents a jar file.
 * 
 * @author Desmond Jackson
 */
public class JavaArchive extends Archive {

	/**
	 * Creates a new jar file representation.
	 * 
	 * @param jarFile The jar file to represent
	 */
	public JavaArchive(JarFile jarFile) {
		super(jarFile);
	}
	
	/**
	 * Closes the underlying Jar file.
	 */
	public void close() {
		try {
			jarFile.close();
		} catch (IOException e) {
			e.printStackTrace();
		}
	}

	@Override
	protected void findClasses() {
		Enumeration<JarEntry> entries = jarFile.entries();
		while (entries.hasMoreElements()) {
			JarEntry entry = entries.nextElement();
			if (entry.isDirectory()) continue;
			try (InputStream in = jarFile.getInputStream(entry)) {
				byte[] bytes = in.readAllBytes();
				if (entry.getName().endsWith(".class"))
					addClass(bytes);
				else
					otherFiles.put(entry.getName(), bytes);
			} catch (IOException e) {
				e.printStackTrace();
			}
		}
	}

	@Override
	public String getName() {
		return jarFile.getName();
	}

}
