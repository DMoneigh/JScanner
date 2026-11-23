package com.jscanner.server.handler.impl;

import java.io.IOException;
import java.io.InputStream;
import java.util.HexFormat;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.zip.CRC32;

import com.jscanner.server.handler.RequestHandler;
import com.sun.net.httpserver.HttpExchange;

/**
 * Serves the static files of the web UI.
 */
public class StaticHandler extends RequestHandler {

	private static final String ROOT = "/com/jscanner/server/web/";

	private static final String CONTENT_SECURITY_POLICY = "default-src 'self'; img-src 'self' data:; style-src 'self'; "
			+ "script-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'self'";

	private static final Map<String, String> ASSETS = Map.of(
			"/", "index.html",
			"/index.html", "index.html",
			"/app.js", "app.js",
			"/app.css", "app.css",
			"/favicon.svg", "favicon.svg",
			"/favicon.ico", "favicon.svg");

	private record Asset(byte[] bytes, String contentType, String etag) {}

	private final Map<String, Asset> cache = new ConcurrentHashMap<>();

	@Override
	protected void execute(HttpExchange exchange) throws IOException {
		allow(exchange, "GET", "HEAD");
		String path = exchange.getRequestURI().getPath();
		if (path.equals("/select") || path.equals("/select/")) {
			exchange.getResponseHeaders().set("Location", "/");
			send(exchange, 302, null, new byte[0]);
			return;
		}
		String file = ASSETS.get(path);
		if (file == null) throw new HttpError(404, "Not found: " + path);
		Asset asset = cache.computeIfAbsent(file, StaticHandler::load);
		if (asset == null) throw new HttpError(404, "Missing web asset: " + file);
		exchange.getResponseHeaders().set("Cache-Control", "no-cache");
		exchange.getResponseHeaders().set("ETag", asset.etag());
		if (asset.contentType().startsWith("text/html")) {
			exchange.getResponseHeaders().set("Content-Security-Policy", CONTENT_SECURITY_POLICY);
		}
		if (asset.etag().equals(exchange.getRequestHeaders().getFirst("If-None-Match"))) {
			send(exchange, 304, null, new byte[0]);
			return;
		}
		send(exchange, 200, asset.contentType(), asset.bytes());
	}

	private static Asset load(String file) {
		try (InputStream in = StaticHandler.class.getResourceAsStream(ROOT + file)) {
			if (in == null) return null;
			byte[] bytes = in.readAllBytes();
			CRC32 crc = new CRC32();
			crc.update(bytes);
			return new Asset(bytes, contentType(file), '"' + HexFormat.of().toHexDigits((int) crc.getValue()) + '"');
		} catch (IOException e) {
			throw new IllegalStateException("Cannot read web asset " + file, e);
		}
	}

	private static String contentType(String file) {
		if (file.endsWith(".html")) return "text/html; charset=utf-8";
		if (file.endsWith(".js")) return "text/javascript; charset=utf-8";
		if (file.endsWith(".css")) return "text/css; charset=utf-8";
		if (file.endsWith(".svg")) return "image/svg+xml";
		return "application/octet-stream";
	}

}
