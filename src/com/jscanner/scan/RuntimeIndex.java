package com.jscanner.scan;

import java.io.IOException;
import java.net.URI;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.TreeSet;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.stream.Stream;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * An index of every class and method in the running Java runtime image.
 *
 * <p>Java 9+ no longer ships {@code rt.jar}; the platform classes live in the jimage
 * ({@code lib/modules}) and are exposed through the {@code jrt:/} file system.</p>
 */
public final class RuntimeIndex {

	/**
	 * A class found in the runtime image.
	 *
	 * @param name The internal class name
	 * @param module The module that contains the class
	 * @param access The class access flags
	 * @param superName The internal name of the super class (null for java/lang/Object)
	 * @param interfaces The internal names of the implemented interfaces
	 * @param methods The sorted, de-duplicated names of the declared methods
	 */
	public record RuntimeClass(String name, String module, int access, String superName,
			List<String> interfaces, List<String> methods) {

		/**
		 * Checks whether the class is public.
		 *
		 * @return true if the class is public
		 */
		public boolean isPublic() {
			return (access & Opcodes.ACC_PUBLIC) != 0;
		}

		/**
		 * Checks whether the class declares a method with the specified name.
		 *
		 * @param method The method name
		 *
		 * @return true if the method is declared
		 */
		public boolean declares(String method) {
			return methods.contains(method);
		}

		/**
		 * Gets the simple class name (without package).
		 *
		 * @return The simple class name
		 */
		public String simpleName() {
			return name.substring(name.lastIndexOf('/') + 1);
		}

	}

	private static volatile CompletableFuture<RuntimeIndex> instance;

	private final Map<String, RuntimeClass> classes;

	private final int failures;

	private final long buildMillis;

	private RuntimeIndex(Map<String, RuntimeClass> classes, int failures, long buildMillis) {
		this.classes = classes;
		this.failures = failures;
		this.buildMillis = buildMillis;
	}

	/**
	 * Starts building the index in the background (if not already started).
	 *
	 * @return The future index
	 */
	public static CompletableFuture<RuntimeIndex> load() {
		CompletableFuture<RuntimeIndex> future = instance;
		if (future == null) {
			synchronized (RuntimeIndex.class) {
				if ((future = instance) == null)
					instance = future = CompletableFuture.supplyAsync(RuntimeIndex::build);
			}
		}
		return future;
	}

	/**
	 * Gets the runtime index, waiting for it to be built if necessary.
	 *
	 * @return The runtime index
	 */
	public static RuntimeIndex get() {
		return load().join();
	}

	/**
	 * Checks whether the index has been built.
	 *
	 * @return true if the index is ready
	 */
	public static boolean isReady() {
		CompletableFuture<RuntimeIndex> future = instance;
		return future != null && future.isDone() && !future.isCompletedExceptionally();
	}

	private static RuntimeIndex build() {
		long start = System.nanoTime();
		Map<String, RuntimeClass> found = new ConcurrentHashMap<>();
		AtomicInteger failures = new AtomicInteger();
		try {
			FileSystem jrt = FileSystems.getFileSystem(URI.create("jrt:/"));
			List<Path> files;
			try (Stream<Path> stream = Files.walk(jrt.getPath("/modules"))) {
				files = stream.filter(path -> {
					String file = path.getFileName() == null ? "" : path.getFileName().toString();
					return file.endsWith(".class") && !file.equals("module-info.class");
				}).toList();
			}
			files.parallelStream().forEach(path -> {
				try {
					RuntimeClass runtimeClass = parse(Files.readAllBytes(path), path.getName(1).toString());
					found.putIfAbsent(runtimeClass.name(), runtimeClass);
				} catch (IOException | RuntimeException e) {
					failures.incrementAndGet();
				}
			});
		} catch (IOException e) {
			throw new IllegalStateException("Unable to read the Java runtime image (jrt:/)", e);
		}
		return new RuntimeIndex(new TreeMap<>(found), failures.get(), (System.nanoTime() - start) / 1_000_000);
	}

	private static RuntimeClass parse(byte[] bytes, String module) {
		ClassReader reader = ClassFiles.reader(bytes);
		TreeSet<String> methods = new TreeSet<>();
		reader.accept(new ClassVisitor(Opcodes.ASM9) {
			@Override
			public MethodVisitor visitMethod(int access, String name, String descriptor, String signature,
					String[] exceptions) {
				if ((access & Opcodes.ACC_SYNTHETIC) == 0 && !name.equals("<clinit>"))
					methods.add(name.intern());
				return null;
			}
		}, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
		String superName = reader.getSuperName();
		List<String> interfaces = new ArrayList<>();
		for (String anInterface : reader.getInterfaces())
			interfaces.add(anInterface.intern());
		return new RuntimeClass(reader.getClassName().intern(), module.intern(), reader.getAccess(),
				superName == null ? null : superName.intern(), List.copyOf(interfaces), List.copyOf(methods));
	}

	/**
	 * Finds a runtime class by internal name.
	 *
	 * @param name The internal (or dotted) class name
	 *
	 * @return null if the class is not part of the runtime
	 */
	public RuntimeClass find(String name) {
		RuntimeClass runtimeClass = classes.get(name);
		return runtimeClass != null ? runtimeClass : classes.get(ClassFiles.internalName(name));
	}

	/**
	 * Searches the runtime for classes matching the query. Exact and simple-name matches rank first.
	 *
	 * @param query The search text (dotted or internal form)
	 *
	 * @param limit The maximum number of results
	 *
	 * @return The matching classes
	 */
	public List<RuntimeClass> search(String query, int limit) {
		String q = ClassFiles.internalName(query == null ? "" : query).toLowerCase(Locale.ROOT);
		if (q.isEmpty()) return List.of();
		record Ranked(RuntimeClass runtimeClass, int rank) {}
		List<Ranked> ranked = new ArrayList<>();
		for (RuntimeClass runtimeClass : classes.values()) {
			String name = runtimeClass.name().toLowerCase(Locale.ROOT);
			String simple = runtimeClass.simpleName().toLowerCase(Locale.ROOT);
			int rank;
			if (name.equals(q)) rank = 0;
			else if (simple.equals(q)) rank = 1;
			else if (simple.startsWith(q)) rank = 2;
			else if (name.startsWith(q)) rank = 3;
			else if (simple.contains(q)) rank = 4;
			else if (name.contains(q)) rank = 5;
			else continue;
			ranked.add(new Ranked(runtimeClass, rank));
		}
		return ranked.stream()
				.sorted(Comparator.comparingInt(Ranked::rank)
						.thenComparing(r -> !r.runtimeClass().isPublic())
						.thenComparing(r -> r.runtimeClass().name().contains("$"))
						.thenComparingInt(r -> r.runtimeClass().name().length())
						.thenComparing(r -> r.runtimeClass().name()))
				.limit(Math.max(1, limit))
				.map(Ranked::runtimeClass)
				.toList();
	}

	/**
	 * Gets the runtime classes and their method names (the format used by the original rt.jar index).
	 *
	 * @return The runtime classes and their method names, sorted by class name
	 */
	public Map<String, List<String>> asMap() {
		Map<String, List<String>> map = new LinkedHashMap<>();
		for (RuntimeClass runtimeClass : classes.values())
			map.put(runtimeClass.name(), runtimeClass.methods());
		return map;
	}

	/**
	 * Gets the number of indexed classes.
	 *
	 * @return The number of indexed classes
	 */
	public int size() {
		return classes.size();
	}

	/**
	 * Gets the number of runtime class files that could not be parsed.
	 *
	 * @return The number of failures
	 */
	public int failures() {
		return failures;
	}

	/**
	 * Gets the time it took to build the index.
	 *
	 * @return The build time in milliseconds
	 */
	public long buildMillis() {
		return buildMillis;
	}

}
