package com.jscanner.scan;

import java.util.List;
import java.util.Set;

/**
 * A class file found while loading an archive.
 *
 * @param path The entry path inside the archive (nested archives are separated by "!/")
 * @param name The internal class name
 * @param major The class file major version
 * @param access The class access flags
 * @param superName The internal name of the super class
 * @param interfaces The internal names of the implemented interfaces
 * @param methods The declared methods as name + descriptor
 * @param bytes The class file bytes
 */
public record ClassEntry(String path, String name, int major, int access, String superName,
		List<String> interfaces, Set<String> methods, byte[] bytes) {

	/**
	 * Checks whether the class declares a method with the exact name and descriptor.
	 *
	 * @param method The method name
	 *
	 * @param descriptor The method descriptor
	 *
	 * @return true if the method is declared
	 */
	public boolean declares(String method, String descriptor) {
		return methods.contains(method + descriptor);
	}

	/**
	 * Checks whether the class declares any method with the specified name.
	 *
	 * @param method The method name
	 *
	 * @return true if a method with the name is declared
	 */
	public boolean declaresName(String method) {
		String prefix = method + "(";
		for (String declared : methods)
			if (declared.startsWith(prefix)) return true;
		return false;
	}

	/**
	 * Gets the Java release that produced the class file.
	 *
	 * @return The Java release name
	 */
	public String javaVersion() {
		return ClassFiles.javaVersion(major);
	}

}
