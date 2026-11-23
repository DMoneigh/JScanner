package com.jscanner.cli.command;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Scanner;

import com.jscanner.cli.command.impl.DateCommand;
import com.jscanner.cli.command.impl.FindCommand;
import com.jscanner.cli.command.impl.GuiCommand;
import com.jscanner.cli.command.impl.InjectCommand;
import com.jscanner.cli.command.impl.ListCommand;
import com.jscanner.cli.command.impl.ProfilesCommand;
import com.jscanner.cli.command.impl.QuitCommand;
import com.jscanner.cli.command.impl.ReadCommand;
import com.jscanner.cli.command.impl.ScanCommand;

/**
 * Handles commands received from the command-line interface.
 * 
 * @author Desmond Jackson
 */
public class CommandHandler extends Thread {

	/**
	 * An array of available commands.
	 */
	private final Command[] commands = new Command[] {
			new DateCommand(), new FindCommand(), new GuiCommand(),
			new ListCommand(), new QuitCommand(), new InjectCommand(),
			new ReadCommand(this), new ScanCommand(), new ProfilesCommand()
	};

	@Override
	public void run() {
		Scanner scanner = new Scanner(System.in);
		while (scanner.hasNextLine())
			handleLine(scanner.nextLine());
		scanner.close();
		System.exit(0);
	}

	/**
	 * Handles a line of input.
	 * 
	 * @param line The line
	 */
	public void handleLine(String line) {
		String[] tokens = tokenize(line);
		if (tokens.length == 0) return;
		handleCommand(tokens[0], Arrays.copyOfRange(tokens, 1, tokens.length));
	}

	/**
	 * Splits a line into arguments. Double quotes group arguments that contain spaces,
	 * e.g. {@code scan "C:\My Files\app.jar"}.
	 * 
	 * @param line The line
	 * 
	 * @return The arguments
	 */
	public static String[] tokenize(String line) {
		List<String> tokens = new ArrayList<String>();
		StringBuilder token = new StringBuilder();
		boolean quoted = false;
		boolean started = false;
		for (char c : line.toCharArray()) {
			if (c == '"') {
				quoted = !quoted;
				started = true;
			} else if (Character.isWhitespace(c) && !quoted) {
				if (started) tokens.add(token.toString());
				token.setLength(0);
				started = false;
			} else {
				token.append(c);
				started = true;
			}
		}
		if (started) tokens.add(token.toString());
		return tokens.toArray(new String[0]);
	}

	/**
	 * Handles a received command.
	 * 
	 * @param name The command name
	 * 
	 * @param arguments The command arguments
	 */
	public void handleCommand(String name, String... arguments) {
		if (name.equalsIgnoreCase("help") || name.equals("?") || name.equalsIgnoreCase("commands")) {
			for (Command command : commands)
				System.out.println(command.getName() + " - " + command.getHelp());
			return;
		}
		for (Command command : commands)
			if (command.getName().equalsIgnoreCase(name)) {
				try {
					if (!command.execute(arguments))
						System.out.println("Usage - " + command.getUsage());
				} catch (RuntimeException e) {
					System.out.println("Error - " + e.getMessage());
				}
				return;
			}
		System.out.println("Unknown command... Type \"help\" for help.");
	}

}
