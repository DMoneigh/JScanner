package com.jscanner.cli.command.impl;

import java.util.List;

import com.jscanner.cli.command.Command;
import com.jscanner.cli.command.CommandHandler;
import com.jscanner.util.FileManager;

/**
 * The "read" command.
 * 
 * @author Desmond Jackson
 */
public class ReadCommand extends Command {

	/**
	 * The commmand handler.
	 */
	private CommandHandler commandHandler;

	/**
	 * Creates a new "read" command instance.
	 * 
	 * @param commandHandler The command handler
	 */
	public ReadCommand(CommandHandler commandHandler) {
		super("read");
		this.commandHandler = commandHandler;
	}

	@Override
	public boolean execute(String... arguments) {
		if (arguments.length > 0) {
			List<String> lines = FileManager.lines(arguments[0]);
			if (lines == null) return true;
			for (String line : lines) {
				String[] tokens = CommandHandler.tokenize(line);
				if (tokens.length > 0 && !tokens[0].equalsIgnoreCase("read"))
					commandHandler.handleLine(line);
			}
			return true;
		}
		return false;
	}

	@Override
	public String getUsage() {
		return "read <file>";
	}

	@Override
	public String getHelp() {
		return "reads JScanner commands from the specified file";
	}

}
