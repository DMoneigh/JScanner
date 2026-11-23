package com.jscanner.server.handler.impl;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.Reader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Base64;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Semaphore;

import com.google.gson.reflect.TypeToken;
import com.jscanner.scan.ArchiveLoader;
import com.jscanner.scan.LoadedArchive;
import com.jscanner.scan.ThreatProfile;
import com.jscanner.scan.ThreatScanner;
import com.jscanner.server.handler.RequestHandler;
import com.jscanner.util.Configuration;
import com.sun.net.httpserver.HttpExchange;

/**
 * Represents the legacy "/scan" endpoint on the web server.
 * 
 * <p>Accepts the original JScanner request format: a JSON object that maps threatening classes to
 * their methods, plus a {@code base64} entry holding the file to scan. Responds with the flagged
 * classes and the methods that were used.</p>
 * 
 * @author Desmond Jackson
 */
public class ScanHandler extends RequestHandler {

	/**
	 * Legacy requests carry the whole file as base64 and must be buffered in memory, so only one is handled at a time.
	 */
	private static final Semaphore LEGACY = new Semaphore(1);

	@Override
	protected void execute(HttpExchange exchange) throws IOException {
		allow(exchange, "POST");
		long max = Configuration.MAX_LEGACY_SCAN_BYTES;
		checkLength(exchange, max * 4 / 3 + 64 * 1024);
		try {
			LEGACY.acquire();
		} catch (InterruptedException e) {
			Thread.currentThread().interrupt();
			throw new HttpError(503, "Server is shutting down");
		}
		try {
			scan(exchange, max);
		} finally {
			LEGACY.release();
		}
	}

	private static void scan(HttpExchange exchange, long max) throws IOException {
		Map<String, List<String>> postData;
		try (Reader reader = new InputStreamReader(new ByteArrayInputStream(readBody(exchange, max * 4 / 3 + 64 * 1024)),
				StandardCharsets.UTF_8)) {
			postData = GSON.fromJson(reader, new TypeToken<Map<String, List<String>>>() {}.getType());
		}
		if (postData == null) throw new HttpError(400, "Expected a JSON object");
		List<String> base64 = postData.remove("base64");
		if (base64 == null || base64.isEmpty() || base64.get(0) == null)
			throw new HttpError(400, "Missing \"base64\" entry with the file to scan");
		String encoded = base64.get(0);
		int comma = encoded.indexOf("base64,");
		if (comma >= 0) encoded = encoded.substring(comma + 7);
		byte[] data = Base64.getMimeDecoder().decode(encoded);
		encoded = null;
		base64.clear();
		if (data.length > max) throw tooLarge(max);

		Map<String, List<String>> threats = new LinkedHashMap<>();
		postData.forEach((owner, methods) -> threats.put(owner, methods == null ? new ArrayList<>() : methods));
		if (threats.isEmpty()) throw new HttpError(400, "No threats were selected");

		ApiHandler.acquire();
		Map<String, List<String>> found;
		try {
			LoadedArchive archive;
			try {
				archive = ArchiveLoader.load(data, "upload");
			} catch (IOException e) {
				throw new HttpError(422, e.getMessage() == null ? "Unreadable archive" : e.getMessage());
			}
			found = ThreatScanner.scan(archive, List.of(ThreatProfile.custom(threats))).legacyFindings();
		} finally {
			ApiHandler.HEAVY_WORK.release();
		}
		sendJson(exchange, 200, found);
	}

}
