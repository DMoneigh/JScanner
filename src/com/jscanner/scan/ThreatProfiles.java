package com.jscanner.scan;

import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.Reader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collection;
import java.util.List;
import java.util.Optional;

import com.google.gson.Gson;
import com.google.gson.reflect.TypeToken;

/**
 * The built-in threat profiles, loaded from {@code threat-profiles.json}.
 */
public final class ThreatProfiles {

	private static final List<ThreatProfile> BUILT_IN = load();

	private ThreatProfiles() {}

	private static List<ThreatProfile> load() {
		try (InputStream in = ThreatProfiles.class.getResourceAsStream("threat-profiles.json")) {
			if (in == null) throw new IllegalStateException("threat-profiles.json is missing from the classpath");
			try (Reader reader = new InputStreamReader(in, StandardCharsets.UTF_8)) {
				List<ThreatProfile> profiles = new Gson().fromJson(reader, new TypeToken<List<ThreatProfile>>() {}.getType());
				return List.copyOf(profiles);
			}
		} catch (IOException e) {
			throw new IllegalStateException("Unable to read threat-profiles.json", e);
		}
	}

	/**
	 * Gets every built-in profile.
	 *
	 * @return The built-in profiles
	 */
	public static List<ThreatProfile> all() {
		return BUILT_IN;
	}

	/**
	 * Finds a built-in profile by id.
	 *
	 * @param id The profile id
	 *
	 * @return The profile, if found
	 */
	public static Optional<ThreatProfile> find(String id) {
		return BUILT_IN.stream().filter(profile -> profile.id().equalsIgnoreCase(id.trim())).findFirst();
	}

	/**
	 * Resolves profile ids to profiles.
	 *
	 * @param ids The profile ids
	 *
	 * @return The profiles
	 *
	 * @throws IllegalArgumentException if an id is unknown
	 */
	public static List<ThreatProfile> resolve(Collection<String> ids) {
		List<ThreatProfile> profiles = new ArrayList<>();
		for (String id : ids) {
			if (id == null || id.isBlank()) continue;
			profiles.add(find(id).orElseThrow(() -> new IllegalArgumentException("Unknown threat profile: " + id)));
		}
		return profiles;
	}

}
