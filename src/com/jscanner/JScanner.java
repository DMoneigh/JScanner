package com.jscanner;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.charset.Charset;
import java.util.ArrayList;
import java.util.List;

import com.jscanner.cli.CommandLineInterface;
import com.jscanner.scan.RuntimeIndex;
import com.jscanner.server.WebServer;
import com.jscanner.ui.impl.JScannerUI;
import com.jscanner.util.Configuration;
import com.jscanner.util.FileManager;
import com.sun.net.httpserver.HttpServer;

/**
 * A Java Malware Defense Tool. 
 * 
 * @author Desmond Jackson
 */
public class JScanner {

	/**
	 * The main method.
	 * 
	 * <pre>
	 * java -jar jscanner.jar                         web UI + interactive command line
	 * java -jar jscanner.jar --serve [-p 4545]       web UI only (no command line)
	 * java -jar jscanner.jar -gui                    desktop UI + web UI + command line
	 * java -jar jscanner.jar scan app.jar            run one command and exit
	 * </pre>
	 * 
	 * @param args Command line arguments
	 */
	public static void main(String[] args) {
		FileManager.createDirectories();
		String env = System.getenv("PORT");
		if (env != null && !env.isBlank()) Configuration.WEB_SERVER_PORT = parsePort(env.trim());
		env = System.getenv("JSCANNER_HOST");
		if (env != null && !env.isBlank()) Configuration.WEB_SERVER_HOST = env.trim();

		boolean serve = false;
		boolean gui = false;
		List<String> command = new ArrayList<String>();
		for (int i = 0; i < args.length; i++) {
			String arg = args[i];
			switch (arg) {
				case "--serve", "-serve" -> serve = true;
				case "-gui", "--gui" -> gui = true;
				case "-p", "--port" -> {
					if (i + 1 < args.length) Configuration.WEB_SERVER_PORT = parsePort(args[++i]);
					else System.out.println("Specify a port number... using " + Configuration.WEB_SERVER_PORT);
				}
				case "--host" -> {
					if (i + 1 < args.length) Configuration.WEB_SERVER_HOST = args[++i];
				}
				case "-h", "--help" -> {
					printUsage();
					return;
				}
				default -> command.add(arg);
			}
		}

		if (!command.isEmpty() && !serve && !gui) {
			System.setIn(new ByteArrayInputStream(quote(command).getBytes(Charset.defaultCharset())));
			RuntimeIndex.load();
			CommandLineInterface.awaitInput();
			return;
		}

		try {
			HttpServer server = WebServer.start();
			System.out.println("JScanner " + Configuration.version() + " (Java " + Runtime.version() + ", ASM "
					+ Configuration.asmVersion() + ") web UI: " + WebServer.url(server));
		} catch (IOException e) {
			System.err.println("Could not start the web server on " + Configuration.WEB_SERVER_HOST + ":"
					+ Configuration.WEB_SERVER_PORT + " - " + e.getMessage());
			if (serve) System.exit(1);
		}
		if (gui) JScannerUI.display();
		if (!serve) CommandLineInterface.awaitInput();
	}

	/**
	 * Parses a port number.
	 * 
	 * @param value The port number
	 * 
	 * @return The port number, or the current port if the value is invalid
	 */
	private static int parsePort(String value) {
		try {
			int port = Integer.parseInt(value);
			if (port >= 0 && port <= 65535) return port;
		} catch (NumberFormatException e) {
			// Reported below.
		}
		System.out.println("Not a real port number... using " + Configuration.WEB_SERVER_PORT);
		return Configuration.WEB_SERVER_PORT;
	}

	/**
	 * Joins arguments into a command line, quoting arguments that contain spaces.
	 * 
	 * @param args The arguments
	 * 
	 * @return The command line
	 */
	private static String quote(List<String> args) {
		List<String> quoted = new ArrayList<String>();
		for (String arg : args)
			quoted.add(arg.isEmpty() || arg.chars().anyMatch(Character::isWhitespace) ? '"' + arg + '"' : arg);
		return String.join(" ", quoted);
	}

	/**
	 * Prints the command line usage.
	 */
	private static void printUsage() {
		System.out.println("JScanner " + Configuration.version() + " - Java Malware Defense Tool");
		System.out.println();
		System.out.println("Usage:");
		System.out.println("  java -jar jscanner.jar                       start the web UI and the interactive command line");
		System.out.println("  java -jar jscanner.jar --serve               start only the web UI");
		System.out.println("  java -jar jscanner.jar -gui                  also open the desktop UI");
		System.out.println("  java -jar jscanner.jar <command> [args...]   run one command and exit (e.g. scan app.jar)");
		System.out.println();
		System.out.println("Options:");
		System.out.println("  -p, --port <port>   web server port (default: $PORT or " + Configuration.DEFAULT_WEB_SERVER_PORT + ")");
		System.out.println("  --host <address>    web server address (default: $JSCANNER_HOST or localhost)");
		System.out.println();
		System.out.println("Type \"help\" at the command line to list commands.");
	}

}
