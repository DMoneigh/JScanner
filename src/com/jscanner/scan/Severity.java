package com.jscanner.scan;

import java.util.Locale;

import com.google.gson.annotations.SerializedName;

/**
 * Severity of a threat category or indicator.
 */
public enum Severity {

	@SerializedName("info") INFO(0),
	@SerializedName("low") LOW(4),
	@SerializedName("medium") MEDIUM(10),
	@SerializedName("high") HIGH(25),
	@SerializedName("critical") CRITICAL(45);

	/**
	 * The weight used when computing the heuristic risk score.
	 */
	private final int weight;

	Severity(int weight) {
		this.weight = weight;
	}

	/**
	 * Gets the risk score weight.
	 *
	 * @return The risk score weight
	 */
	public int weight() {
		return weight;
	}

	/**
	 * Gets the lower-case label.
	 *
	 * @return The lower-case label
	 */
	public String label() {
		return name().toLowerCase(Locale.ROOT);
	}

}
