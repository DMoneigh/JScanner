package com.jscanner.cli.command.impl;

import java.util.Locale;

import com.jscanner.cli.command.Command;
import com.jscanner.scan.ClassFiles;
import com.jscanner.scan.ThreatProfile;
import com.jscanner.scan.ThreatProfiles;
import com.jscanner.scan.ThreatRule;

/**
 * The "profiles" command.
 */
public class ProfilesCommand extends Command {

	/**
	 * Creates a new "profiles" command instance.
	 */
	public ProfilesCommand() {
		super("profiles");
	}

	@Override
	public boolean execute(String... arguments) {
		for (ThreatProfile profile : ThreatProfiles.all()) {
			if (arguments.length > 0 && !profile.id().equalsIgnoreCase(arguments[0])) continue;
			System.out.printf(Locale.ROOT, "%-22s %-9s %s%n", profile.id(), profile.severity().label(), profile.name());
			if (arguments.length > 0) {
				System.out.println("  " + profile.description());
				for (ThreatRule rule : profile.rules())
					System.out.println("  " + ClassFiles.dottedName(rule.owner()) + " "
							+ (rule.anyMethod() ? "(any method)" : String.join(", ", rule.methods())));
				for (String string : profile.strings())
					System.out.println("  \"" + string + "\"");
			}
		}
		return true;
	}

	@Override
	public String getUsage() {
		return "profiles [profile id]";
	}

	@Override
	public String getHelp() {
		return "lists the built-in threat profiles used by \"scan\"";
	}

}
