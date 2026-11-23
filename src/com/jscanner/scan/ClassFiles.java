package com.jscanner.scan;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.ClassNode;

/**
 * Class file utilities built on ObjectWeb ASM.
 */
public final class ClassFiles {

	/**
	 * The class file magic number.
	 */
	public static final int MAGIC = 0xCAFEBABE;

	/**
	 * The newest class file major version understood by the bundled ASM release.
	 */
	public static final int MAX_SUPPORTED_MAJOR = Opcodes.V28 & 0xFFFF;

	private ClassFiles() {}

	/**
	 * Checks whether the bytes look like a Java class file. Mach-O universal binaries share the
	 * 0xCAFEBABE magic, so the major version is checked as well.
	 *
	 * @param bytes The bytes (at least the first 8 are needed)
	 *
	 * @return true if the bytes start with a class file header
	 */
	public static boolean isClassFile(byte[] bytes) {
		return bytes.length >= 8 && readInt(bytes, 0) == MAGIC && major(bytes) >= 45 && major(bytes) < 0x0100;
	}

	/**
	 * Checks whether the bytes look like a ZIP (jar/war/ear) archive.
	 *
	 * @param bytes The bytes (at least the first 4 are needed)
	 *
	 * @return true if the bytes start with a ZIP local file or empty archive header
	 */
	public static boolean isZip(byte[] bytes) {
		return bytes.length >= 4 && bytes[0] == 'P' && bytes[1] == 'K'
				&& ((bytes[2] == 3 && bytes[3] == 4) || (bytes[2] == 5 && bytes[3] == 6));
	}

	/**
	 * How many bytes from the end of a file must be read to find a ZIP end-of-central-directory record.
	 */
	public static final int ZIP_TAIL_BYTES = 0xFFFF + 22;

	/**
	 * Finds ZIP data that does not start at the beginning of a file, such as a jar behind a launch script or a
	 * polyglot file (Windows executable + jar). The JVM finds the ZIP directory from the end of the file, so such
	 * files still run with {@code java -jar}.
	 *
	 * @param tail The end of the file (the last {@link #ZIP_TAIL_BYTES} bytes, or the whole file)
	 *
	 * @param length The length of the whole file
	 *
	 * @return The number of bytes in front of the ZIP data, or -1 if there is no ZIP directory
	 */
	public static long zipPrefixLength(byte[] tail, long length) {
		int stop = Math.max(0, tail.length - ZIP_TAIL_BYTES);
		for (int i = tail.length - 22; i >= stop; i--) {
			if (tail[i] != 'P' || tail[i + 1] != 'K' || tail[i + 2] != 5 || tail[i + 3] != 6) continue;
			if (i + 22 + u16(tail, i + 20) > tail.length) continue;
			long directorySize = u32(tail, i + 12);
			long directoryOffset = u32(tail, i + 16);
			if (directorySize == 0xFFFFFFFFL || directoryOffset == 0xFFFFFFFFL) return -1;
			long prefix = length - tail.length + i - directorySize - directoryOffset;
			return prefix >= 0 ? prefix : -1;
		}
		return -1;
	}

	private static int u16(byte[] bytes, int offset) {
		return (bytes[offset] & 0xFF) | (bytes[offset + 1] & 0xFF) << 8;
	}

	private static long u32(byte[] bytes, int offset) {
		return u16(bytes, offset) | (long) u16(bytes, offset + 2) << 16;
	}

	/**
	 * Gets the class file major version.
	 *
	 * @param bytes The class file bytes
	 *
	 * @return The major version
	 */
	public static int major(byte[] bytes) {
		return ((bytes[6] & 0xFF) << 8) | (bytes[7] & 0xFF);
	}

	/**
	 * Converts a class file major version to a Java release name.
	 *
	 * @param major The major version
	 *
	 * @return The Java release name, e.g. "Java 8" or "Java 25"
	 */
	public static String javaVersion(int major) {
		if (major <= 45) return "Java 1.1";
		if (major <= 48) return "Java 1." + (major - 44);
		return "Java " + (major - 44);
	}

	/**
	 * Creates a class reader. Class files newer than ASM supports are read in a best-effort
	 * compatibility mode by presenting them as the newest supported version.
	 *
	 * @param bytes The class file bytes
	 *
	 * @return The class reader
	 */
	public static ClassReader reader(byte[] bytes) {
		if (bytes.length >= 8 && major(bytes) > MAX_SUPPORTED_MAJOR && major(bytes) < 0x0100) {
			byte[] copy = bytes.clone();
			copy[6] = (byte) (MAX_SUPPORTED_MAJOR >>> 8);
			copy[7] = (byte) MAX_SUPPORTED_MAJOR;
			return new ClassReader(copy);
		}
		return new ClassReader(bytes);
	}

	/**
	 * Reads a class node.
	 *
	 * @param bytes The class file bytes
	 *
	 * @param flags The {@link ClassReader} parsing flags
	 *
	 * @return The class node
	 */
	public static ClassNode readNode(byte[] bytes, int flags) {
		ClassNode node = new ClassNode();
		reader(bytes).accept(node, flags);
		return node;
	}

	/**
	 * Converts a class name to its internal form (java/lang/Object).
	 *
	 * @param name The class name in dotted or internal form
	 *
	 * @return The internal name
	 */
	public static String internalName(String name) {
		String trimmed = name.trim();
		if (trimmed.endsWith(".class")) trimmed = trimmed.substring(0, trimmed.length() - 6);
		return trimmed.replace('.', '/');
	}

	/**
	 * Converts an internal class name to its dotted form.
	 *
	 * @param internalName The internal name
	 *
	 * @return The dotted name
	 */
	public static String dottedName(String internalName) {
		return internalName.replace('/', '.');
	}

	private static int readInt(byte[] bytes, int offset) {
		return ((bytes[offset] & 0xFF) << 24) | ((bytes[offset + 1] & 0xFF) << 16)
				| ((bytes[offset + 2] & 0xFF) << 8) | (bytes[offset + 3] & 0xFF);
	}

}
