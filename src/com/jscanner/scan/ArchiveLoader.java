package com.jscanner.scan;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.channels.SeekableByteChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.HexFormat;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.jar.Attributes;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import java.util.jar.Manifest;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

import com.jscanner.scan.LoadedArchive.ManifestInfo;

/**
 * Loads class files and archives (jar, war, ear, zip), including archives nested inside archives.
 */
public final class ArchiveLoader {

	/**
	 * Safety limits that protect against zip bombs and runaway nesting.
	 *
	 * @param maxBytes The maximum number of uncompressed bytes read from class files and nested archives
	 * @param maxEntries The maximum number of archive entries
	 * @param maxDepth The maximum nesting depth of archives inside archives
	 */
	public record Limits(long maxBytes, int maxEntries, int maxDepth) {

		/**
		 * The default limits.
		 */
		public static final Limits DEFAULT = new Limits(768L * 1024 * 1024, 250_000, 4);

	}

	private static final Set<String> ARCHIVE_EXTENSIONS = Set.of(".jar", ".war", ".ear", ".zip", ".rar", ".sar", ".har");

	private static final Set<String> NATIVE_EXTENSIONS = Set.of(".dll", ".so", ".dylib", ".jnilib");

	private static final Set<String> EXECUTABLE_EXTENSIONS = Set.of(".exe", ".scr", ".msi", ".com", ".bat", ".cmd",
			".ps1", ".vbs", ".vbe", ".jse", ".wsf", ".hta", ".lnk");

	private static final Set<String> SCRIPT_EXTENSIONS = Set.of(".sh", ".command", ".py", ".pl");

	private static final Pattern CLASS_PATH_PREFIX = Pattern.compile("^(META-INF/versions/\\d+/|BOOT-INF/classes/|WEB-INF/classes/)");

	private static final int MAX_EXAMPLES = 8;

	private static final int MAX_ERRORS = 100;

	private ArchiveLoader() {}

	/**
	 * Loads a file from disk.
	 *
	 * @param path The class file or archive
	 *
	 * @return The loaded archive
	 *
	 * @throws IOException if the file cannot be read or is not a class file or archive
	 */
	public static LoadedArchive load(Path path) throws IOException {
		return load(path, Limits.DEFAULT);
	}

	/**
	 * Loads a file from disk.
	 *
	 * @param path The class file or archive
	 *
	 * @param limits The safety limits
	 *
	 * @return The loaded archive
	 *
	 * @throws IOException if the file cannot be read or is not a class file or archive
	 */
	public static LoadedArchive load(Path path, Limits limits) throws IOException {
		return load(path, path.getFileName().toString(), limits);
	}

	/**
	 * Loads a file from disk under a display name (e.g. the original name of an uploaded file).
	 *
	 * @param path The class file or archive
	 *
	 * @param displayName The file name to report
	 *
	 * @param limits The safety limits
	 *
	 * @return The loaded archive
	 *
	 * @throws IOException if the file cannot be read or is not a class file or archive
	 */
	public static LoadedArchive load(Path path, String displayName, Limits limits) throws IOException {
		byte[] head;
		try (InputStream in = Files.newInputStream(path)) {
			head = in.readNBytes(8);
		}
		String name = displayName == null || displayName.isBlank() ? "upload" : displayName.replaceAll("^.*[\\\\/]", "");
		long prepended = 0;
		if (!ClassFiles.isZip(head) && !ClassFiles.isClassFile(head)) {
			prepended = zipPrefixLength(path);
			if (prepended <= 0)
				throw new IOException("Not a Java class file or archive (expected a .class, .jar, .war, .ear or .zip file)");
		}
		if (prepended > 0 || ClassFiles.isZip(head)) {
			Session session = new Session(name, limits);
			session.size = Files.size(path);
			session.sha256 = sha256(path);
			session.type = archiveType(name);
			if (prepended > 0) session.prependedData(name, prepended, head);
			session.readZip(path, "", 0, null);
			return session.finish();
		}
		return load(Files.readAllBytes(path), name, limits);
	}

	private static long zipPrefixLength(Path path) throws IOException {
		try (SeekableByteChannel channel = Files.newByteChannel(path)) {
			long length = channel.size();
			ByteBuffer tail = ByteBuffer.allocate((int) Math.min(length, ClassFiles.ZIP_TAIL_BYTES));
			channel.position(length - tail.capacity());
			while (tail.hasRemaining() && channel.read(tail) > 0) {
				// Keep reading until the buffer is full.
			}
			return ClassFiles.zipPrefixLength(tail.array(), length);
		}
	}

	/**
	 * Loads a class file or archive from memory.
	 *
	 * @param data The bytes
	 *
	 * @param name The file name
	 *
	 * @return The loaded archive
	 *
	 * @throws IOException if the data is not a class file or archive
	 */
	public static LoadedArchive load(byte[] data, String name) throws IOException {
		return load(data, name, Limits.DEFAULT);
	}

	/**
	 * Loads a class file or archive from memory.
	 *
	 * @param data The bytes
	 *
	 * @param name The file name
	 *
	 * @param limits The safety limits
	 *
	 * @return The loaded archive
	 *
	 * @throws IOException if the data is not a class file or archive
	 */
	public static LoadedArchive load(byte[] data, String name, Limits limits) throws IOException {
		String fileName = name == null || name.isBlank() ? "upload" : name.replaceAll("^.*[\\\\/]", "");
		Session session = new Session(fileName, limits);
		session.size = data.length;
		session.sha256 = sha256(data);
		if (ClassFiles.isClassFile(data)) {
			session.type = "class";
			session.addClass(data, null, null, true);
		} else if (ClassFiles.isZip(data) || ClassFiles.zipPrefixLength(data, data.length) > 0) {
			session.type = archiveType(fileName);
			if (!ClassFiles.isZip(data)) session.prependedData(fileName, ClassFiles.zipPrefixLength(data, data.length), data);
			Path temp = Files.createTempFile("jscanner-", ".zip");
			try {
				Files.write(temp, data);
				session.readZip(temp, "", 0, data);
			} finally {
				Files.deleteIfExists(temp);
			}
		} else {
			throw new IOException("Not a Java class file or archive (expected a .class, .jar, .war, .ear or .zip file)");
		}
		return session.finish();
	}

	private static String archiveType(String name) {
		String lower = name.toLowerCase(Locale.ROOT);
		for (String extension : List.of(".war", ".ear", ".zip"))
			if (lower.endsWith(extension)) return extension.substring(1);
		return "jar";
	}

	private static String extension(String lowerName) {
		String file = lowerName.substring(lowerName.lastIndexOf('/') + 1);
		int dot = file.lastIndexOf('.');
		return dot < 0 ? "" : file.substring(dot);
	}

	private static String sha256(byte[] data) {
		return HexFormat.of().formatHex(digest().digest(data));
	}

	private static String sha256(Path path) throws IOException {
		MessageDigest digest = digest();
		try (InputStream in = new DigestInputStream(Files.newInputStream(path), digest)) {
			in.transferTo(OutputStream.nullOutputStream());
		}
		return HexFormat.of().formatHex(digest.digest());
	}

	private static MessageDigest digest() {
		try {
			return MessageDigest.getInstance("SHA-256");
		} catch (NoSuchAlgorithmException e) {
			throw new IllegalStateException(e);
		}
	}

	/**
	 * Collects indicators, merging repeated occurrences.
	 */
	private static final class Indicators {

		private final Map<String, Severity> severities = new LinkedHashMap<>();

		private final Map<String, String> details = new LinkedHashMap<>();

		private final Map<String, Integer> counts = new LinkedHashMap<>();

		private final Map<String, List<String>> examples = new LinkedHashMap<>();

		void add(Severity severity, String title, String detail, String example) {
			severities.putIfAbsent(title, severity);
			details.putIfAbsent(title, detail);
			counts.merge(title, 1, Integer::sum);
			List<String> list = examples.computeIfAbsent(title, key -> new ArrayList<>());
			if (example != null && list.size() < MAX_EXAMPLES && !list.contains(example)) list.add(example);
		}

		List<Indicator> toList() {
			List<Indicator> indicators = new ArrayList<>();
			for (String title : severities.keySet())
				indicators.add(new Indicator(severities.get(title), title, details.get(title), counts.get(title),
						List.copyOf(examples.get(title))));
			indicators.sort((a, b) -> b.severity().compareTo(a.severity()));
			return indicators;
		}

	}

	/**
	 * The state of a single load operation.
	 */
	private static final class Session {

		private final long start = System.nanoTime();

		private final String name;

		private final Limits limits;

		private final List<ClassEntry> classes = new ArrayList<>();

		private final List<String> nested = new ArrayList<>();

		private final Map<Integer, Integer> versions = new TreeMap<>();

		private final Indicators indicators = new Indicators();

		private final List<String> errors = new ArrayList<>();

		private String type;

		private long size;

		private String sha256;

		private long bytesRead;

		private int entries;

		private int resources;

		private int errorCount;

		private boolean limitHit;

		private Map<String, String> manifestAttributes;

		private String mainClass;

		private boolean signed;

		Session(String name, Limits limits) {
			this.name = name;
			this.limits = limits;
		}

		void readZip(Path file, String prefix, int depth, byte[] data) throws IOException {
			JarFile jar;
			try {
				jar = new JarFile(file.toFile(), false);
			} catch (IOException e) {
				indicators.add(Severity.MEDIUM, "Corrupt ZIP structure",
						"The central directory could not be read, so entries were recovered by streaming the local headers. "
								+ "Malformed archives are sometimes used to evade scanners.", prefix.isEmpty() ? name : prefix);
				readZipStream(data != null ? new ByteArrayInputStream(data) : Files.newInputStream(file), prefix, depth);
				return;
			}
			try (jar) {
				if (depth == 0) readManifest(jar);
				Enumeration<JarEntry> enumeration = jar.entries();
				while (enumeration.hasMoreElements() && !limitHit) {
					JarEntry entry = enumeration.nextElement();
					if (entry.isDirectory()) continue;
					if (!countEntry()) return;
					String entryName = entry.getName();
					checkEntryName(entryName, prefix + entryName, depth);
					try (InputStream in = jar.getInputStream(entry)) {
						readEntry(in, entryName, prefix + entryName, depth);
					} catch (IOException | RuntimeException e) {
						error(prefix + entryName, e);
					}
				}
			}
		}

		private void readZipStream(InputStream input, String prefix, int depth) throws IOException {
			try (ZipInputStream zip = new ZipInputStream(input)) {
				ZipEntry entry;
				while (!limitHit && (entry = zip.getNextEntry()) != null) {
					if (entry.isDirectory()) continue;
					if (!countEntry()) return;
					String entryName = entry.getName();
					checkEntryName(entryName, prefix + entryName, depth);
					try {
						readEntry(zip, entryName, prefix + entryName, depth);
					} catch (IOException | RuntimeException e) {
						error(prefix + entryName, e);
						return;
					}
				}
			}
		}

		private boolean countEntry() {
			if (++entries > limits.maxEntries()) {
				limit("The archive has more than " + limits.maxEntries() + " entries.");
				return false;
			}
			return true;
		}

		private void checkEntryName(String entryName, String fullPath, int depth) {
			if (entryName.startsWith("/") || entryName.startsWith("../") || entryName.contains("/../")
					|| entryName.matches("^[A-Za-z]:.*"))
				indicators.add(Severity.MEDIUM, "Suspicious entry paths",
						"Entry names containing absolute paths, '..' segments or drive letters can overwrite files when extracted (zip slip).",
						fullPath);
			String upper = entryName.toUpperCase(Locale.ROOT);
			if (depth == 0 && upper.startsWith("META-INF/") && upper.indexOf('/', 9) < 0
					&& (upper.endsWith(".SF") || upper.endsWith(".RSA") || upper.endsWith(".DSA") || upper.endsWith(".EC")))
				signed = true;
		}

		private void readEntry(InputStream in, String entryName, String fullPath, int depth) throws IOException {
			byte[] head = in.readNBytes(8);
			String lower = entryName.toLowerCase(Locale.ROOT);
			String extension = extension(lower);
			boolean classExtension = extension.equals(".class");
			if (ClassFiles.isClassFile(head)) {
				byte[] bytes = readRest(head, in, fullPath);
				if (bytes != null) addClass(bytes, entryName, fullPath, classExtension);
			} else if (ClassFiles.isZip(head) || ARCHIVE_EXTENSIONS.contains(extension)) {
				readNested(head, in, extension, fullPath, depth);
			} else if (classExtension) {
				errorCount++;
				addError(fullPath + ": not a valid class file (missing 0xCAFEBABE header)");
				indicators.add(Severity.MEDIUM, "Encrypted or invalid .class entries",
						"Entries named .class that are not class files. Malware loaders often store encrypted classes and decrypt them at runtime.",
						fullPath);
			} else {
				resources++;
				if (NATIVE_EXTENSIONS.contains(extension) || lower.matches(".*\\.so\\.\\d+(\\.\\d+)*$"))
					indicators.add(Severity.LOW, "Bundled native libraries",
							"Native libraries run outside the JVM sandbox. Common in legitimate libraries, but review unexpected ones.",
							fullPath);
				else if (EXECUTABLE_EXTENSIONS.contains(extension))
					indicators.add(Severity.HIGH, "Bundled Windows executables or scripts",
							"Executables and scripts packaged inside a Java archive are frequently dropped to disk and launched.",
							fullPath);
				else if (SCRIPT_EXTENSIONS.contains(extension))
					indicators.add(Severity.LOW, "Bundled shell scripts", "Scripts packaged inside the archive.", fullPath);
			}
		}

		private void readNested(byte[] head, InputStream in, String extension, String fullPath, int depth) throws IOException {
			boolean zipHeader = ClassFiles.isZip(head);
			if (zipHeader && depth + 1 > limits.maxDepth()) {
				skipDeepArchive(fullPath);
				return;
			}
			byte[] bytes = readRest(head, in, fullPath);
			if (bytes == null) return;
			if (!zipHeader) {
				long prepended = ClassFiles.zipPrefixLength(bytes, bytes.length);
				if (prepended <= 0) {
					resources++;
					return;
				}
				if (depth + 1 > limits.maxDepth()) {
					skipDeepArchive(fullPath);
					return;
				}
				prependedData(fullPath, prepended, bytes);
			}
			nested.add(fullPath);
			if (!ARCHIVE_EXTENSIONS.contains(extension))
				indicators.add(Severity.MEDIUM, "Archive hidden under a non-archive name",
						"A ZIP/JAR archive is stored with a misleading file extension. Droppers hide second-stage payloads this way.",
						fullPath);
			Path temp = Files.createTempFile("jscanner-nested-", ".zip");
			try {
				Files.write(temp, bytes);
				readZip(temp, fullPath + "!/", depth + 1, bytes);
			} finally {
				Files.deleteIfExists(temp);
			}
		}

		private void skipDeepArchive(String fullPath) {
			resources++;
			indicators.add(Severity.LOW, "Deeply nested archives skipped",
					"Archives nested more than " + limits.maxDepth() + " levels deep were not scanned.", fullPath);
		}

		void prependedData(String path, long length, byte[] head) {
			boolean executable = head.length >= 2 && head[0] == 'M' && head[1] == 'Z';
			boolean installer = head.length >= 4 && (head[0] & 0xFF) == 0xD0 && (head[1] & 0xFF) == 0xCF
					&& (head[2] & 0xFF) == 0x11 && (head[3] & 0xFF) == 0xE0;
			if (executable || installer) {
				indicators.add(Severity.HIGH, "Archive disguised as a Windows program",
						"The file is both a Windows " + (executable ? "executable" : "installer/Office document")
								+ " and a runnable Java archive (a polyglot). Malware uses this to slip jars past filters.",
						path + " (" + length + " bytes before the ZIP data)");
			} else {
				boolean script = head.length >= 2 && head[0] == '#' && head[1] == '!';
				indicators.add(Severity.MEDIUM, "Data prepended to archive",
						"Bytes precede the ZIP data, yet the JVM still runs the jar. Spring Boot \"fully executable\" jars do this "
								+ "with a shell launch script; polyglot malware (e.g. HTA + JAR) does it to disguise the jar.",
						path + " (" + length + " bytes" + (script ? ", starts with a shell script" : "") + ")");
			}
		}

		private byte[] readRest(byte[] head, InputStream in, String fullPath) throws IOException {
			long budget = limits.maxBytes() - bytesRead;
			if (budget <= head.length) {
				limit("More than " + (limits.maxBytes() >> 20) + " MB would have to be decompressed (stopped at " + fullPath + ").");
				return null;
			}
			int max = (int) Math.min(Integer.MAX_VALUE - 64L, budget - head.length + 1);
			byte[] rest = in.readNBytes(max);
			if ((long) head.length + rest.length > budget) {
				limit("More than " + (limits.maxBytes() >> 20) + " MB would have to be decompressed (stopped at " + fullPath + ").");
				return null;
			}
			bytesRead += head.length + rest.length;
			byte[] bytes = new byte[head.length + rest.length];
			System.arraycopy(head, 0, bytes, 0, head.length);
			System.arraycopy(rest, 0, bytes, head.length, rest.length);
			return bytes;
		}

		void addClass(byte[] bytes, String entryName, String fullPath, boolean classExtension) {
			String location = fullPath == null ? name : fullPath;
			try {
				ClassReader reader = ClassFiles.reader(bytes);
				String className = reader.getClassName();
				Set<String> methods = new HashSet<>();
				reader.accept(new ClassVisitor(Opcodes.ASM9) {
					@Override
					public MethodVisitor visitMethod(int access, String methodName, String descriptor, String signature,
							String[] exceptions) {
						methods.add(methodName + descriptor);
						return null;
					}
				}, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
				int major = ClassFiles.major(bytes);
				String path = fullPath == null ? className + ".class" : fullPath;
				classes.add(new ClassEntry(path, className, major, reader.getAccess(), reader.getSuperName(),
						List.of(reader.getInterfaces()), Set.copyOf(methods), bytes));
				versions.merge(major, 1, Integer::sum);
				if (major > ClassFiles.MAX_SUPPORTED_MAJOR)
					indicators.add(Severity.INFO, "Class files newer than ASM supports",
							"These classes target a Java release newer than the bundled ASM; they were parsed in compatibility mode.",
							path + " (" + ClassFiles.javaVersion(major) + ")");
				if (entryName == null) return;
				if (!classExtension)
					indicators.add(Severity.HIGH, "Class file hidden under a non-.class name",
							"Compiled Java classes disguised as resources are a common way to smuggle payloads past scanners.", path);
				else if (!CLASS_PATH_PREFIX.matcher(entryName).replaceFirst("").equals(className + ".class"))
					indicators.add(Severity.LOW, "Class stored under an unexpected path",
							"The entry path does not match the class name inside it, which usually means custom class loading or obfuscation.",
							path + " -> " + className);
			} catch (RuntimeException e) {
				errorCount++;
				addError(location + ": malformed class file (" + e + ")");
				indicators.add(Severity.MEDIUM, "Malformed class files",
						"Class files that cannot be parsed. They may target an unsupported Java version or be crafted to crash analysis tools.",
						location);
			}
		}

		private void readManifest(JarFile jar) {
			try {
				Manifest manifest = jar.getManifest();
				if (manifest == null) return;
				Map<String, String> attributes = new LinkedHashMap<>();
				for (Map.Entry<Object, Object> attribute : manifest.getMainAttributes().entrySet()) {
					if (attributes.size() >= 40) break;
					String value = String.valueOf(attribute.getValue());
					attributes.put(String.valueOf(attribute.getKey()), value.length() > 300 ? value.substring(0, 300) + "..." : value);
				}
				manifestAttributes = attributes;
				Attributes main = manifest.getMainAttributes();
				mainClass = main.getValue(Attributes.Name.MAIN_CLASS);
				for (String agent : List.of("Premain-Class", "Agent-Class", "Launcher-Agent-Class"))
					if (main.getValue(agent) != null)
						indicators.add(Severity.HIGH, "Java agent entry point",
								"The manifest declares a Java agent, which can intercept and rewrite every class the JVM loads.",
								agent + ": " + main.getValue(agent));
				for (String redefine : List.of("Can-Redefine-Classes", "Can-Retransform-Classes"))
					if ("true".equalsIgnoreCase(main.getValue(redefine)))
						indicators.add(Severity.MEDIUM, "Agent may redefine loaded classes",
								"The agent requests permission to modify classes that are already loaded.", redefine + ": true");
				for (String open : List.of("Add-Opens", "Add-Exports"))
					if (main.getValue(open) != null)
						indicators.add(Severity.MEDIUM, "Opens JDK internals",
								"The manifest breaks module encapsulation to reach JDK internals.", open + ": " + main.getValue(open));
				if (main.getValue("Boot-Class-Path") != null)
					indicators.add(Severity.MEDIUM, "Extends the boot class path",
							"Classes on the boot class path are loaded with full platform trust.", "Boot-Class-Path: " + main.getValue("Boot-Class-Path"));
				if (main.getValue("Enable-Native-Access") != null)
					indicators.add(Severity.LOW, "Requests native access",
							"The manifest enables restricted native (FFM/JNI) operations.", "Enable-Native-Access: " + main.getValue("Enable-Native-Access"));
			} catch (IOException | RuntimeException e) {
				error("META-INF/MANIFEST.MF", e);
				indicators.add(Severity.LOW, "Unreadable manifest", "The jar manifest could not be parsed.", "META-INF/MANIFEST.MF");
			}
		}

		private void limit(String message) {
			if (limitHit) return;
			limitHit = true;
			indicators.add(Severity.HIGH, "Archive exceeds safety limits",
					"Loading stopped early, so the scan is incomplete. Extremely large or deeply nested archives can be decompression bombs.",
					message);
		}

		private void error(String path, Exception e) {
			errorCount++;
			addError(path + ": " + (e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage()));
		}

		private void addError(String message) {
			if (errors.size() < MAX_ERRORS) errors.add(message);
		}

		LoadedArchive finish() {
			if (signed)
				indicators.add(Severity.INFO, "Signed archive",
						"The jar contains signature files. Signatures were not verified; malware can be signed too.", null);
			Map<String, Integer> javaVersions = new LinkedHashMap<>();
			for (Map.Entry<Integer, Integer> version : versions.entrySet())
				javaVersions.merge(ClassFiles.javaVersion(version.getKey()), version.getValue(), Integer::sum);
			ManifestInfo manifest = manifestAttributes == null ? null : new ManifestInfo(mainClass, manifestAttributes, signed);
			long millis = (System.nanoTime() - start) / 1_000_000;
			return new LoadedArchive(name, type, size, sha256, classes, resources, entries, nested, javaVersions,
					manifest, indicators.toList(), errors, errorCount, millis);
		}

	}

}
