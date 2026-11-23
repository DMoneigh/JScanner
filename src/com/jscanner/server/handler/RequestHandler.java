package com.jscanner.server.handler;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.URI;
import java.net.URISyntaxException;
import java.net.URLDecoder;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Pattern;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonParseException;
import com.jscanner.util.Configuration;
import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpHandler;

/**
 * Handles requests sent to the web server. Handlers are shared between threads, so all request
 * state lives in the {@link HttpExchange}.
 * 
 * @author Desmond Jackson
 */
public abstract class RequestHandler implements HttpHandler {

	/**
	 * The JSON serializer.
	 */
	public static final Gson GSON = new GsonBuilder().disableHtmlEscaping().create();

	/**
	 * An error that is reported to the client with an HTTP status code.
	 */
	public static final class HttpError extends RuntimeException {

		private static final long serialVersionUID = 1L;

		private final int status;

		/**
		 * Creates a new HTTP error.
		 * 
		 * @param status The HTTP status code
		 * 
		 * @param message The message shown to the client
		 */
		public HttpError(int status, String message) {
			super(message);
			this.status = status;
		}

		/**
		 * Gets the HTTP status code.
		 * 
		 * @return The HTTP status code
		 */
		public int status() {
			return status;
		}

	}

	/**
	 * Executes when a request is received.
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @throws IOException if the response cannot be written
	 */
	protected abstract void execute(HttpExchange exchange) throws IOException;

	@Override
	public void handle(HttpExchange exchange) throws IOException {
		try (exchange) {
			exchange.getResponseHeaders().set("X-Content-Type-Options", "nosniff");
			exchange.getResponseHeaders().set("Referrer-Policy", "no-referrer");
			exchange.getResponseHeaders().set("Cross-Origin-Resource-Policy", "same-origin");
			try {
				checkRequestOrigin(exchange);
				execute(exchange);
			} catch (HttpError e) {
				sendError(exchange, e.status(), e.getMessage());
			} catch (JsonParseException | IllegalArgumentException e) {
				sendError(exchange, 400, e.getMessage() == null ? "Bad request" : e.getMessage());
			} catch (IOException e) {
				if (exchange.getResponseCode() == -1) sendError(exchange, 400, e.getMessage() == null ? "I/O error" : e.getMessage());
			} catch (RuntimeException | OutOfMemoryError e) {
				e.printStackTrace();
				if (exchange.getResponseCode() == -1) sendError(exchange, 500, "Internal error: " + e);
			}
		} catch (IOException e) {
			// The client went away; nothing left to do.
		}
	}

	/**
	 * Rejects requests that other web sites could have forged.
	 * 
	 * <p>A loopback-bound server only answers to loopback host names and IP addresses, which defeats DNS rebinding
	 * (a hostile site resolving its own name to 127.0.0.1 to read the API). State-changing requests must also come
	 * from the same site, so a page on another site cannot upload or delete archives.</p>
	 * 
	 * @param exchange The HTTP exchange
	 */
	protected static void checkRequestOrigin(HttpExchange exchange) {
		String host = exchange.getRequestHeaders().getFirst("Host");
		if (exchange.getLocalAddress().getAddress().isLoopbackAddress() && host != null && !hostAllowed(hostName(host)))
			throw new HttpError(403, "Requests for host \"" + host + "\" are not allowed (DNS rebinding protection). "
					+ "Open JScanner via localhost or 127.0.0.1, or set JSCANNER_ALLOWED_HOSTS.");
		if (SAFE_METHODS.contains(exchange.getRequestMethod())) return;
		String site = exchange.getRequestHeaders().getFirst("Sec-Fetch-Site");
		if (site != null) {
			if (site.equalsIgnoreCase("cross-site")) throw new HttpError(403, "Cross-site requests are not allowed");
			return;
		}
		String origin = exchange.getRequestHeaders().getFirst("Origin");
		if (origin == null) return;
		try {
			URI uri = new URI(origin);
			if (uri.getHost() != null && (uri.getRawAuthority().equalsIgnoreCase(host) || loopbackName(hostName(uri.getHost()))))
				return;
		} catch (URISyntaxException e) {
			// Rejected below.
		}
		throw new HttpError(403, "Cross-origin requests are not allowed");
	}

	private static final Set<String> SAFE_METHODS = Set.of("GET", "HEAD", "OPTIONS");

	private static final Pattern IPV4 = Pattern.compile("\\d{1,3}(\\.\\d{1,3}){3}");

	private static String hostName(String host) {
		String name = host.trim().toLowerCase(Locale.ROOT);
		if (name.startsWith("[")) {
			int end = name.indexOf(']');
			return end < 0 ? name : name.substring(0, end + 1);
		}
		int colon = name.indexOf(':');
		if (colon >= 0 && colon == name.lastIndexOf(':')) name = name.substring(0, colon);
		return name.endsWith(".") ? name.substring(0, name.length() - 1) : name;
	}

	private static boolean loopbackName(String name) {
		// IP literals cannot be rebound to another address, so only DNS names need to be checked.
		return name.equals("localhost") || name.endsWith(".localhost") || name.startsWith("[") || IPV4.matcher(name).matches();
	}

	private static boolean hostAllowed(String name) {
		return loopbackName(name) || Configuration.ALLOWED_HOSTS.contains("*") || Configuration.ALLOWED_HOSTS.contains(name);
	}

	/**
	 * Sends an error message as JSON.
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @param status The HTTP status code
	 * 
	 * @param message The message
	 * 
	 * @throws IOException if the response cannot be written
	 */
	protected static void sendError(HttpExchange exchange, int status, String message) throws IOException {
		if (exchange.getResponseCode() != -1) return;
		drain(exchange);
		Map<String, Object> error = new LinkedHashMap<>();
		error.put("error", message);
		error.put("status", status);
		sendJson(exchange, status, error);
	}

	/**
	 * Sends an object as JSON.
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @param status The HTTP status code
	 * 
	 * @param body The object to serialize
	 * 
	 * @throws IOException if the response cannot be written
	 */
	protected static void sendJson(HttpExchange exchange, int status, Object body) throws IOException {
		exchange.getResponseHeaders().set("Cache-Control", "no-store");
		send(exchange, status, "application/json; charset=utf-8", GSON.toJson(body).getBytes(StandardCharsets.UTF_8));
	}

	/**
	 * Sends a response.
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @param status The HTTP status code
	 * 
	 * @param contentType The content type, or null for an empty response
	 * 
	 * @param body The response body
	 * 
	 * @throws IOException if the response cannot be written
	 */
	protected static void send(HttpExchange exchange, int status, String contentType, byte[] body) throws IOException {
		if (contentType != null) exchange.getResponseHeaders().set("Content-Type", contentType);
		boolean empty = body.length == 0 || status == 204 || status == 304 || exchange.getRequestMethod().equals("HEAD");
		exchange.sendResponseHeaders(status, empty ? -1 : body.length);
		if (!empty) {
			try (OutputStream out = exchange.getResponseBody()) {
				out.write(body);
			}
		}
	}

	/**
	 * Reads the request body.
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @param maxBytes The maximum number of bytes accepted
	 * 
	 * @return The request body
	 * 
	 * @throws IOException if the body cannot be read
	 */
	protected static byte[] readBody(HttpExchange exchange, long maxBytes) throws IOException {
		checkLength(exchange, maxBytes);
		try (InputStream in = exchange.getRequestBody()) {
			byte[] body = in.readNBytes((int) Math.min(Integer.MAX_VALUE - 8, maxBytes + 1));
			if (body.length > maxBytes) throw tooLarge(maxBytes);
			return body;
		}
	}

	/**
	 * Reads a JSON request body.
	 * 
	 * @param <T> The type to read
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @param type The type to read
	 * 
	 * @return The parsed body, or null if the body is empty
	 * 
	 * @throws IOException if the body cannot be read
	 */
	protected static <T> T readJson(HttpExchange exchange, Class<T> type) throws IOException {
		String body = new String(readBody(exchange, 4 * 1024 * 1024), StandardCharsets.UTF_8);
		return body.isBlank() ? null : GSON.fromJson(body, type);
	}

	/**
	 * Rejects requests whose declared length exceeds a limit.
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @param maxBytes The maximum number of bytes accepted
	 */
	protected static void checkLength(HttpExchange exchange, long maxBytes) {
		String length = exchange.getRequestHeaders().getFirst("Content-Length");
		if (length != null) {
			try {
				if (Long.parseLong(length.trim()) > maxBytes) throw tooLarge(maxBytes);
			} catch (NumberFormatException e) {
				throw new HttpError(400, "Invalid Content-Length");
			}
		}
	}

	/**
	 * Creates a "payload too large" error.
	 * 
	 * @param maxBytes The limit
	 * 
	 * @return The error
	 */
	protected static HttpError tooLarge(long maxBytes) {
		return new HttpError(413, "The upload is larger than the " + (maxBytes / (1024 * 1024)) + " MB limit");
	}

	/**
	 * Parses the query string.
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @return The query parameters (first value wins)
	 */
	protected static Map<String, String> query(HttpExchange exchange) {
		Map<String, String> parameters = new LinkedHashMap<>();
		String query = exchange.getRequestURI().getRawQuery();
		if (query == null || query.isEmpty()) return parameters;
		for (String pair : query.split("&")) {
			if (pair.isEmpty()) continue;
			int equals = pair.indexOf('=');
			String key = URLDecoder.decode(equals < 0 ? pair : pair.substring(0, equals), StandardCharsets.UTF_8);
			String value = equals < 0 ? "" : URLDecoder.decode(pair.substring(equals + 1), StandardCharsets.UTF_8);
			parameters.putIfAbsent(key, value);
		}
		return parameters;
	}

	/**
	 * Gets a required query parameter.
	 * 
	 * @param parameters The query parameters
	 * 
	 * @param name The parameter name
	 * 
	 * @return The value
	 */
	protected static String required(Map<String, String> parameters, String name) {
		String value = parameters.get(name);
		if (value == null || value.isEmpty()) throw new HttpError(400, "Missing query parameter: " + name);
		return value;
	}

	/**
	 * Gets an integer query parameter.
	 * 
	 * @param parameters The query parameters
	 * 
	 * @param name The parameter name
	 * 
	 * @param fallback The default value
	 * 
	 * @param min The minimum value
	 * 
	 * @param max The maximum value
	 * 
	 * @return The value, clamped to the range
	 */
	protected static int integer(Map<String, String> parameters, String name, int fallback, int min, int max) {
		String value = parameters.get(name);
		if (value == null || value.isEmpty()) return fallback;
		try {
			return Math.max(min, Math.min(max, Integer.parseInt(value.trim())));
		} catch (NumberFormatException e) {
			throw new HttpError(400, "Query parameter " + name + " must be a number");
		}
	}

	/**
	 * Ensures that the request uses one of the allowed methods.
	 * 
	 * @param exchange The HTTP exchange
	 * 
	 * @param allowed The allowed methods
	 */
	protected static void allow(HttpExchange exchange, String... allowed) {
		String method = exchange.getRequestMethod();
		for (String candidate : allowed)
			if (candidate.equals(method)) return;
		exchange.getResponseHeaders().set("Allow", String.join(", ", allowed));
		throw new HttpError(405, "Method " + method + " not allowed");
	}

	/**
	 * Discards an unread request body so the connection can be reused.
	 * 
	 * @param exchange The HTTP exchange
	 */
	private static void drain(HttpExchange exchange) {
		try (InputStream in = exchange.getRequestBody()) {
			in.skip(16L * 1024 * 1024);
		} catch (IOException e) {
			// Ignored; the connection will be closed.
		}
	}

}
