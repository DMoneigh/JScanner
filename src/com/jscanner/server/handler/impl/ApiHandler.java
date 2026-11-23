package com.jscanner.server.handler.impl;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.Semaphore;

import com.jscanner.scan.ArchiveLoader;
import com.jscanner.scan.BytecodePrinter;
import com.jscanner.scan.ClassEntry;
import com.jscanner.scan.ClassFiles;
import com.jscanner.scan.LoadedArchive;
import com.jscanner.scan.RuntimeIndex;
import com.jscanner.scan.ScanReport;
import com.jscanner.scan.ThreatProfile;
import com.jscanner.scan.ThreatProfiles;
import com.jscanner.scan.ThreatRule;
import com.jscanner.scan.ThreatScanner;
import com.jscanner.server.ArchiveStore;
import com.jscanner.server.handler.RequestHandler;
import com.jscanner.util.Configuration;
import com.sun.net.httpserver.HttpExchange;

/**
 * The JSON API used by the web UI.
 *
 * <pre>
 * GET    /api/info                         versions and limits
 * GET    /api/profiles                     built-in threat profiles
 * GET    /api/runtime/classes?q=&amp;limit=    search the Java runtime's classes
 * GET    /api/runtime/class?name=          a runtime class and its methods
 * GET    /api/archives                     archives held in memory
 * POST   /api/archives?name=               upload a .class/.jar/.war/.ear/.zip (raw request body)
 * GET    /api/archives/{id}                archive summary
 * DELETE /api/archives/{id}                forget an archive
 * POST   /api/archives/{id}/scan           scan: {"profiles": [ids], "rules": [{"owner", "methods"}], "strings": [fragments]}
 * GET    /api/archives/{id}/classes?q=     list classes
 * GET    /api/archives/{id}/class?path=    class overview (fields and methods)
 * GET    /api/archives/{id}/bytecode?path=&amp;method=&amp;desc=&amp;insn=   method disassembly
 * GET    /api/archives/{id}/bytecode?path=&amp;full=1                    class disassembly
 * </pre>
 */
public class ApiHandler extends RequestHandler {

	/**
	 * A scan request.
	 */
	static final class ScanRequest {

		List<String> profiles;

		List<RuleRequest> rules;

		List<String> strings;

	}

	/**
	 * A custom rule in a scan request.
	 */
	static final class RuleRequest {

		String owner;

		List<String> methods;

	}

	private final ArchiveStore store;

	/**
	 * Limits concurrent memory-heavy work (loading, scanning) across all handlers.
	 */
	static final Semaphore HEAVY_WORK = new Semaphore(Math.max(2, Runtime.getRuntime().availableProcessors()));

	/**
	 * Creates the API handler.
	 *
	 * @param store The archive store
	 */
	public ApiHandler(ArchiveStore store) {
		this.store = store;
	}

	@Override
	protected void execute(HttpExchange exchange) throws IOException {
		String path = exchange.getRequestURI().getPath().substring("/api/".length());
		if (path.endsWith("/")) path = path.substring(0, path.length() - 1);
		String[] parts = path.split("/");
		switch (parts[0]) {
			case "info" -> {
				allow(exchange, "GET");
				sendJson(exchange, 200, info());
			}
			case "profiles" -> {
				allow(exchange, "GET");
				sendJson(exchange, 200, ThreatProfiles.all());
			}
			case "runtime" -> runtime(exchange, parts);
			case "archives" -> archives(exchange, parts);
			default -> throw new HttpError(404, "Unknown API endpoint: /api/" + path);
		}
	}

	private Map<String, Object> info() {
		Map<String, Object> info = new LinkedHashMap<>();
		info.put("name", "JScanner");
		info.put("version", Configuration.version());
		Map<String, Object> java = new LinkedHashMap<>();
		java.put("version", Runtime.version().toString());
		java.put("feature", Runtime.version().feature());
		java.put("vendor", System.getProperty("java.vendor"));
		java.put("vm", System.getProperty("java.vm.name"));
		java.put("release", Configuration.javaRelease());
		info.put("java", java);
		Map<String, Object> asm = new LinkedHashMap<>();
		asm.put("version", Configuration.asmVersion());
		asm.put("newestClassFile", ClassFiles.javaVersion(ClassFiles.MAX_SUPPORTED_MAJOR));
		info.put("asm", asm);
		Map<String, Object> runtime = new LinkedHashMap<>();
		boolean ready = RuntimeIndex.isReady();
		runtime.put("ready", ready);
		if (ready) {
			RuntimeIndex index = RuntimeIndex.get();
			runtime.put("classes", index.size());
			runtime.put("buildMillis", index.buildMillis());
		}
		info.put("runtimeIndex", runtime);
		info.put("profiles", ThreatProfiles.all().size());
		info.put("maxUploadBytes", Configuration.MAX_UPLOAD_BYTES);
		info.put("archives", store.list().size());
		return info;
	}

	private void runtime(HttpExchange exchange, String[] parts) throws IOException {
		allow(exchange, "GET");
		Map<String, String> query = query(exchange);
		String action = parts.length > 1 ? parts[1] : "";
		RuntimeIndex index = RuntimeIndex.get();
		if (action.equals("classes")) {
			List<Map<String, Object>> classes = new ArrayList<>();
			for (RuntimeIndex.RuntimeClass runtimeClass : index.search(query.getOrDefault("q", ""), integer(query, "limit", 25, 1, 200))) {
				Map<String, Object> item = new LinkedHashMap<>();
				item.put("name", runtimeClass.name());
				item.put("module", runtimeClass.module());
				item.put("public", runtimeClass.isPublic());
				item.put("methods", runtimeClass.methods().size());
				classes.add(item);
			}
			sendJson(exchange, 200, classes);
		} else if (action.equals("class")) {
			RuntimeIndex.RuntimeClass runtimeClass = index.find(required(query, "name"));
			if (runtimeClass == null) throw new HttpError(404, "No such class in the Java runtime: " + query.get("name"));
			Map<String, Object> item = new LinkedHashMap<>();
			item.put("name", runtimeClass.name());
			item.put("module", runtimeClass.module());
			item.put("public", runtimeClass.isPublic());
			item.put("superName", runtimeClass.superName());
			item.put("interfaces", runtimeClass.interfaces());
			item.put("methods", runtimeClass.methods());
			sendJson(exchange, 200, item);
		} else {
			throw new HttpError(404, "Unknown runtime endpoint");
		}
	}

	private void archives(HttpExchange exchange, String[] parts) throws IOException {
		if (parts.length == 1) {
			allow(exchange, "GET", "POST");
			if (exchange.getRequestMethod().equals("POST")) upload(exchange);
			else sendJson(exchange, 200, store.list());
			return;
		}
		LoadedArchive archive = store.get(parts[1]);
		if (parts.length == 2) {
			allow(exchange, "GET", "DELETE");
			if (exchange.getRequestMethod().equals("DELETE")) {
				if (!store.remove(parts[1])) throw new HttpError(404, "Unknown archive");
				send(exchange, 204, null, new byte[0]);
				return;
			}
			sendJson(exchange, 200, require(archive).summary());
			return;
		}
		require(archive);
		Map<String, String> query = query(exchange);
		switch (parts[2]) {
			case "scan" -> {
				allow(exchange, "POST");
				sendJson(exchange, 200, scan(archive, readJson(exchange, ScanRequest.class)));
			}
			case "classes" -> {
				allow(exchange, "GET");
				sendJson(exchange, 200, classes(archive, query));
			}
			case "class" -> {
				allow(exchange, "GET");
				ClassEntry entry = classEntry(archive, query);
				sendJson(exchange, 200, parse(() -> BytecodePrinter.describe(entry)));
			}
			case "bytecode" -> {
				allow(exchange, "GET");
				ClassEntry entry = classEntry(archive, query);
				if (query.containsKey("full")) {
					sendJson(exchange, 200, Map.of("path", entry.path(), "text", parse(() -> BytecodePrinter.classText(entry))));
					return;
				}
				String method = required(query, "method");
				int insn = integer(query, "insn", -1, -1, Integer.MAX_VALUE);
				BytecodePrinter.MethodListing listing = parse(() -> BytecodePrinter.method(entry, method, query.get("desc"), insn));
				if (listing == null) throw new HttpError(404, "No such method: " + method);
				sendJson(exchange, 200, listing);
			}
			default -> throw new HttpError(404, "Unknown archive endpoint: " + parts[2]);
		}
	}

	private static LoadedArchive require(LoadedArchive archive) {
		if (archive == null)
			throw new HttpError(404, "Unknown archive. It may have been removed from memory; please upload it again.");
		return archive;
	}

	private static ClassEntry classEntry(LoadedArchive archive, Map<String, String> query) {
		ClassEntry entry = archive.classAt(required(query, "path"));
		if (entry == null) throw new HttpError(404, "No class at " + query.get("path"));
		return entry;
	}

	private static <T> T parse(java.util.function.Supplier<T> parser) {
		try {
			return parser.get();
		} catch (HttpError e) {
			throw e;
		} catch (RuntimeException e) {
			throw new HttpError(422, "The class file could not be parsed: " + e);
		}
	}

	private void upload(HttpExchange exchange) throws IOException {
		long max = Configuration.MAX_UPLOAD_BYTES;
		checkLength(exchange, max);
		String name = query(exchange).get("name");
		if (name == null || name.isBlank()) name = exchange.getRequestHeaders().getFirst("X-File-Name");
		acquire();
		try {
			Path temp = Files.createTempFile("jscanner-upload-", ".bin");
			try {
				long total = 0;
				try (InputStream in = exchange.getRequestBody(); OutputStream out = Files.newOutputStream(temp)) {
					byte[] buffer = new byte[64 * 1024];
					int read;
					while ((read = in.read(buffer)) > 0) {
						total += read;
						if (total > max) throw tooLarge(max);
						out.write(buffer, 0, read);
					}
				}
				if (total == 0) throw new HttpError(400, "The upload is empty");
				LoadedArchive archive;
				try {
					archive = ArchiveLoader.load(temp, name, ArchiveLoader.Limits.DEFAULT);
				} catch (IOException e) {
					throw new HttpError(422, e.getMessage() == null ? "Unreadable archive" : e.getMessage());
				}
				store.put(archive);
				sendJson(exchange, 201, archive.summary());
			} finally {
				Files.deleteIfExists(temp);
			}
		} finally {
			HEAVY_WORK.release();
		}
	}

	private ScanReport scan(LoadedArchive archive, ScanRequest request) {
		List<ThreatProfile> profiles = new ArrayList<>();
		boolean anyRequested = false;
		if (request != null && request.profiles != null) {
			anyRequested = true;
			profiles.addAll(ThreatProfiles.resolve(request.profiles));
		}
		if (request != null && (request.rules != null || request.strings != null)) {
			anyRequested = true;
			List<ThreatRule> rules = new ArrayList<>();
			if (request.rules != null)
				for (RuleRequest rule : request.rules)
					if (rule != null && rule.owner != null && !rule.owner.isBlank())
						rules.add(ThreatRule.of(rule.owner, rule.methods == null ? List.of() : rule.methods));
			List<String> strings = request.strings == null ? List.of() : request.strings;
			ThreatProfile custom = ThreatProfile.custom(rules, strings);
			if (!custom.rules().isEmpty() || !custom.strings().isEmpty()) profiles.add(custom);
		}
		if (!anyRequested) profiles.addAll(ThreatProfiles.all());
		if (profiles.isEmpty()) throw new HttpError(400, "Select at least one threat profile or custom rule");
		acquire();
		try {
			return ThreatScanner.scan(archive, profiles);
		} finally {
			HEAVY_WORK.release();
		}
	}

	private static Map<String, Object> classes(LoadedArchive archive, Map<String, String> query) {
		String filter = query.getOrDefault("q", "").trim().toLowerCase(Locale.ROOT);
		int limit = integer(query, "limit", 2000, 1, 50_000);
		List<Map<String, Object>> classes = new ArrayList<>();
		int matched = 0;
		for (ClassEntry entry : archive.classes()) {
			if (!filter.isEmpty() && !entry.path().toLowerCase(Locale.ROOT).contains(filter)
					&& !ClassFiles.dottedName(entry.name()).toLowerCase(Locale.ROOT).contains(filter)) continue;
			if (++matched > limit) continue;
			Map<String, Object> item = new LinkedHashMap<>();
			item.put("path", entry.path());
			item.put("name", entry.name());
			item.put("javaVersion", entry.javaVersion());
			item.put("methods", entry.methods().size());
			item.put("size", entry.bytes().length);
			classes.add(item);
		}
		Map<String, Object> result = new LinkedHashMap<>();
		result.put("total", archive.classes().size());
		result.put("matched", matched);
		result.put("truncated", matched > limit);
		result.put("classes", classes);
		return result;
	}

	static void acquire() {
		try {
			HEAVY_WORK.acquire();
		} catch (InterruptedException e) {
			Thread.currentThread().interrupt();
			throw new HttpError(503, "Server is shutting down");
		}
	}

}
