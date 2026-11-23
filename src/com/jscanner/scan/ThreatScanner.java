package com.jscanner.scan;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ConstantDynamic;
import org.objectweb.asm.Handle;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.InvokeDynamicInsnNode;
import org.objectweb.asm.tree.LdcInsnNode;
import org.objectweb.asm.tree.LineNumberNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;

import com.jscanner.scan.ScanReport.Api;
import com.jscanner.scan.ScanReport.Category;
import com.jscanner.scan.ScanReport.Location;

/**
 * Scans the bytecode of a loaded archive for references to threatening APIs.
 *
 * <p>Besides plain {@code invoke*} instructions, the scanner inspects {@code invokedynamic}
 * bootstrap methods and arguments (method references such as {@code Runtime.getRuntime()::exec}),
 * method handle constants, condy constants, calls made through subclasses, and string constants that
 * name flagged classes (a common reflection-based obfuscation trick).</p>
 */
public final class ThreatScanner {

	/**
	 * The parsing flags. Frames are skipped; debug information is kept for line numbers.
	 * {@link BytecodePrinter} must use the same flags so instruction indexes line up.
	 */
	static final int PARSE_FLAGS = ClassReader.SKIP_FRAMES;

	/**
	 * The maximum number of locations reported per API.
	 */
	public static final int MAX_LOCATIONS_PER_API = 250;

	/**
	 * The id of the synthetic category for class names found in string constants.
	 */
	public static final String STRING_CATEGORY_ID = "class-name-strings";

	static final String KIND_CALL = "call";

	static final String KIND_METHOD_REFERENCE = "method-reference";

	static final String KIND_BOOTSTRAP = "bootstrap";

	static final String KIND_METHOD_HANDLE = "method-handle";

	static final String KIND_STRING = "string";

	private record RuleRef(int profile, ThreatRule rule) {}

	private record StringRule(int profile, String pattern, String lowerPattern) {}

	private record Candidate(int profile, ThreatRule rule, boolean inherited) {}

	private record Site(ClassEntry entry, String className, String method, String methodDesc, int line, int insn) {}

	/**
	 * Accumulates findings for one API.
	 */
	private static final class ApiAccumulator {

		final String owner;

		final String name;

		int count;

		final Set<String> kinds = new LinkedHashSet<>();

		final Set<String> via = new LinkedHashSet<>();

		final List<Location> locations = new ArrayList<>();

		ApiAccumulator(String owner, String name) {
			this.owner = owner;
			this.name = name;
		}

		Api toApi() {
			return new Api(owner, name, count, List.copyOf(kinds), List.copyOf(via), List.copyOf(locations),
					count > locations.size());
		}

	}

	private final LoadedArchive archive;

	private final List<ThreatProfile> profiles;

	private final Map<String, List<RuleRef>> rulesByOwner = new HashMap<>();

	private final List<StringRule> stringRules = new ArrayList<>();

	private final Map<String, List<Candidate>> candidates = new HashMap<>();

	private final List<Map<String, ApiAccumulator>> results = new ArrayList<>();

	private final Map<String, ApiAccumulator> stringResults = new LinkedHashMap<>();

	private final TypeHierarchy hierarchy;

	private final boolean[] matched;

	private int methods;

	private long instructions;

	private int failedClasses;

	private ThreatScanner(LoadedArchive archive, List<ThreatProfile> profiles) {
		this.archive = archive;
		this.profiles = List.copyOf(profiles);
		for (int i = 0; i < this.profiles.size(); i++) {
			results.add(new LinkedHashMap<>());
			for (ThreatRule rule : this.profiles.get(i).rules())
				rulesByOwner.computeIfAbsent(rule.owner(), key -> new ArrayList<>()).add(new RuleRef(i, rule));
			for (String pattern : this.profiles.get(i).strings())
				stringRules.add(new StringRule(i, pattern, pattern.toLowerCase(Locale.ROOT)));
		}
		this.matched = new boolean[this.profiles.size()];
		this.hierarchy = new TypeHierarchy(archive.classesByName(), RuntimeIndex.get());
	}

	/**
	 * Scans an archive.
	 *
	 * @param archive The archive
	 *
	 * @param profiles The threat profiles to apply
	 *
	 * @return The scan report
	 */
	public static ScanReport scan(LoadedArchive archive, List<ThreatProfile> profiles) {
		return new ThreatScanner(archive, profiles).run();
	}

	private ScanReport run() {
		long start = System.nanoTime();
		for (ClassEntry entry : archive.classes()) {
			ClassNode node;
			try {
				node = ClassFiles.readNode(entry.bytes(), PARSE_FLAGS);
			} catch (RuntimeException e) {
				failedClasses++;
				continue;
			}
			for (MethodNode method : node.methods)
				scanMethod(entry, node, method);
		}
		return buildReport((System.nanoTime() - start) / 1_000_000);
	}

	private void scanMethod(ClassEntry entry, ClassNode node, MethodNode method) {
		methods++;
		int line = -1;
		int index = 0;
		for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; insn = insn.getNext(), index++) {
			if (insn.getOpcode() >= 0) instructions++;
			switch (insn) {
				case LineNumberNode lineNumber -> line = lineNumber.line;
				case MethodInsnNode call ->
						check(call.owner, call.name, call.desc, KIND_CALL, site(entry, node, method, line, index));
				case InvokeDynamicInsnNode indy -> {
					Site site = site(entry, node, method, line, index);
					check(indy.bsm.getOwner(), indy.bsm.getName(), indy.bsm.getDesc(), KIND_BOOTSTRAP, site);
					for (Object argument : indy.bsmArgs)
						constant(argument, KIND_METHOD_REFERENCE, site);
				}
				case LdcInsnNode ldc -> {
					if (ldc.cst instanceof String || ldc.cst instanceof Handle || ldc.cst instanceof ConstantDynamic)
						constant(ldc.cst, KIND_METHOD_HANDLE, site(entry, node, method, line, index));
				}
				default -> {}
			}
		}
	}

	private static Site site(ClassEntry entry, ClassNode node, MethodNode method, int line, int index) {
		return new Site(entry, node.name, method.name, method.desc, line, index);
	}

	private void constant(Object constant, String handleKind, Site site) {
		switch (constant) {
			case Handle handle -> check(handle.getOwner(), handle.getName(), handle.getDesc(), handleKind, site);
			case ConstantDynamic condy -> {
				Handle bootstrap = condy.getBootstrapMethod();
				check(bootstrap.getOwner(), bootstrap.getName(), bootstrap.getDesc(), KIND_BOOTSTRAP, site);
				for (int i = 0; i < condy.getBootstrapMethodArgumentCount(); i++)
					constant(condy.getBootstrapMethodArgument(i), KIND_METHOD_HANDLE, site);
			}
			case String string -> {
				classNameString(string, site);
				stringPatterns(string, site);
			}
			default -> {}
		}
	}

	private void stringPatterns(String string, Site site) {
		if (stringRules.isEmpty() || string.length() < 3) return;
		String lower = string.toLowerCase(Locale.ROOT);
		String shown = string.length() > 300 ? string.substring(0, 300) + "\u2026" : string;
		for (StringRule rule : stringRules)
			if (lower.contains(rule.lowerPattern()))
				record(results.get(rule.profile()), "", rule.pattern(), KIND_STRING, null, shown, site);
	}

	private void classNameString(String string, Site site) {
		if (string.length() < 5 || string.length() > 200 || string.indexOf(' ') >= 0) return;
		if (string.indexOf('.') < 0 && string.indexOf('/') < 0) return;
		String owner = ClassFiles.internalName(string);
		if (!rulesByOwner.containsKey(owner)) return;
		record(stringResults, owner, "*", KIND_STRING, null, null, site);
	}

	private void check(String owner, String name, String desc, String kind, Site site) {
		List<Candidate> list = candidates.computeIfAbsent(owner, this::candidatesFor);
		if (list.isEmpty()) return;
		java.util.Arrays.fill(matched, false);
		for (Candidate candidate : list) {
			if (matched[candidate.profile()] || !candidate.rule().matches(name)) continue;
			if (candidate.inherited()) {
				ClassEntry own = archive.classesByName().get(owner);
				if (own != null && own.declares(name, desc)) continue;
				if (candidate.rule().anyMethod() && !hierarchy.declares(candidate.rule().owner(), name)) continue;
			}
			matched[candidate.profile()] = true;
			record(results.get(candidate.profile()), candidate.rule().owner(), name, kind,
					candidate.inherited() ? owner : null, desc, site);
		}
	}

	private List<Candidate> candidatesFor(String owner) {
		List<Candidate> list = new ArrayList<>();
		for (RuleRef ref : rulesByOwner.getOrDefault(owner, List.of()))
			list.add(new Candidate(ref.profile(), ref.rule(), false));
		for (String supertype : hierarchy.supertypes(owner))
			for (RuleRef ref : rulesByOwner.getOrDefault(supertype, List.of()))
				list.add(new Candidate(ref.profile(), ref.rule(), true));
		return list;
	}

	private static void record(Map<String, ApiAccumulator> target, String owner, String name, String kind,
			String calledAs, String targetDesc, Site site) {
		ApiAccumulator api = target.computeIfAbsent(owner + '#' + name, key -> new ApiAccumulator(owner, name));
		api.count++;
		api.kinds.add(kind);
		if (calledAs != null) api.via.add(calledAs);
		if (api.locations.size() < MAX_LOCATIONS_PER_API)
			api.locations.add(new Location(site.entry().path(), site.className(), site.method(), site.methodDesc(),
					site.line(), site.insn(), kind, calledAs, targetDesc));
	}

	private ScanReport buildReport(long durationMs) {
		List<Category> categories = new ArrayList<>();
		int findings = 0;
		int apiCount = 0;
		for (int i = 0; i < profiles.size(); i++) {
			Category category = category(profiles.get(i), results.get(i));
			if (category == null) continue;
			categories.add(category);
			findings += category.findings();
			apiCount += category.apis().size();
		}
		Category strings = category(new ThreatProfile(STRING_CATEGORY_ID, "Flagged class names in strings", Severity.MEDIUM,
				"String constants that spell out a flagged class name, e.g. Class.forName(\"java.lang.Runtime\"). "
						+ "Malware uses reflection like this to hide which APIs it calls.", List.of(), List.of()), stringResults);
		if (strings != null) {
			categories.add(strings);
			findings += strings.findings();
			apiCount += strings.apis().size();
		}
		categories.sort(Comparator.comparing(Category::severity).reversed()
				.thenComparing(Comparator.comparingInt(Category::findings).reversed()));

		List<Indicator> indicators = archive.indicators();
		double score = 0;
		for (Category category : categories)
			score += category.severity().weight() * (1 + 0.25 * Math.min(category.apis().size() - 1, 4));
		for (Indicator indicator : indicators)
			score += indicator.severity().weight() * 0.6;
		int risk = (int) Math.min(100, Math.round(score));
		String level = risk == 0 ? "clean" : risk < 15 ? "low" : risk < 40 ? "medium" : risk < 70 ? "high" : "critical";

		List<String> profileIds = profiles.stream().map(ThreatProfile::id).toList();
		ScanReport.Stats stats = new ScanReport.Stats(archive.classes().size() - failedClasses, methods, instructions,
				findings, apiCount, failedClasses);
		return new ScanReport(archive.summary(), profileIds, new ScanReport.Risk(risk, level), stats,
				List.copyOf(categories), indicators, durationMs);
	}

	private static Category category(ThreatProfile profile, Map<String, ApiAccumulator> found) {
		if (found.isEmpty()) return null;
		List<Api> apis = found.values().stream()
				.map(ApiAccumulator::toApi)
				.sorted(Comparator.comparingInt(Api::count).reversed().thenComparing(Api::owner).thenComparing(Api::name))
				.toList();
		int findings = apis.stream().mapToInt(Api::count).sum();
		return new Category(profile.id(), profile.name(), profile.severity(), profile.description(), findings, apis);
	}

}
