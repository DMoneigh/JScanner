package com.jscanner.server;

import java.io.IOException;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.util.concurrent.Executors;

import com.jscanner.scan.RuntimeIndex;
import com.jscanner.server.handler.impl.ApiHandler;
import com.jscanner.server.handler.impl.ScanHandler;
import com.jscanner.server.handler.impl.StaticHandler;
import com.jscanner.util.Configuration;
import com.sun.net.httpserver.HttpServer;

/**
 * The web server that hosts the JScanner web UI and its JSON API.
 * 
 * @author Desmond Jackson
 */
public class WebServer {

	/**
	 * Starts the web server on the configured host and port.
	 * 
	 * @return The running server
	 * 
	 * @throws IOException if the server cannot be started (e.g. the port is in use)
	 */
	public static HttpServer start() throws IOException {
		return start(Configuration.WEB_SERVER_HOST, Configuration.WEB_SERVER_PORT);
	}

	/**
	 * Starts the web server.
	 * 
	 * @param host The address to bind to: "localhost" for both IPv4 and IPv6 loopback, "0.0.0.0" for all interfaces
	 * 
	 * @param port The port to start the web server on (0 for any free port)
	 * 
	 * @return The running server
	 * 
	 * @throws IOException if the server cannot be started (e.g. the port is in use)
	 */
	public static HttpServer start(String host, int port) throws IOException {
		RuntimeIndex.load();
		ArchiveStore store = new ArchiveStore(Configuration.MAX_STORED_ARCHIVES, Configuration.MAX_STORED_BYTES);
		StaticHandler staticHandler = new StaticHandler();
		ApiHandler apiHandler = new ApiHandler(store);
		ScanHandler scanHandler = new ScanHandler();
		boolean localhost = host.equalsIgnoreCase("localhost");
		HttpServer server = create(InetAddress.getByName(localhost ? "127.0.0.1" : host), port,
				staticHandler, apiHandler, scanHandler);
		if (localhost) {
			// Clients may resolve "localhost" to ::1 first, so also listen on the IPv6 loopback when available.
			try {
				create(InetAddress.getByName("::1"), server.getAddress().getPort(), staticHandler, apiHandler, scanHandler);
			} catch (IOException | RuntimeException e) {
				// IPv6 is unavailable; IPv4 loopback is enough.
			}
		}
		return server;
	}

	private static HttpServer create(InetAddress address, int port, StaticHandler staticHandler, ApiHandler apiHandler,
			ScanHandler scanHandler) throws IOException {
		HttpServer server = HttpServer.create(new InetSocketAddress(address, port), 64);
		server.createContext("/", staticHandler);
		server.createContext("/api/", apiHandler);
		server.createContext("/scan", scanHandler);
		server.setExecutor(Executors.newVirtualThreadPerTaskExecutor());
		server.start();
		return server;
	}

	/**
	 * Gets a browsable URL for a running server.
	 * 
	 * @param server The server
	 * 
	 * @return The URL
	 */
	public static String url(HttpServer server) {
		InetSocketAddress address = server.getAddress();
		InetAddress inet = address.getAddress();
		String host = inet.isAnyLocalAddress() ? "localhost" : inet.getHostAddress();
		if (host.contains(":")) host = "[" + host + "]";
		return "http://" + host + ":" + address.getPort() + "/";
	}

}
