package com.jscanner.scan;

import java.util.List;

/**
 * A notable property of an archive that is not a method call, such as a Java agent manifest
 * entry or a class file hidden under a resource name.
 *
 * @param severity The severity
 * @param title The short title
 * @param detail The explanation
 * @param count The number of occurrences
 * @param examples Example entries or values (capped)
 */
public record Indicator(Severity severity, String title, String detail, int count, List<String> examples) {}
