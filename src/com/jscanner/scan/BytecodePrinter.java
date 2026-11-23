package com.jscanner.scan;

import java.io.PrintWriter;
import java.io.StringWriter;
import java.util.ArrayList;
import java.util.List;
import java.util.StringJoiner;

import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.FieldNode;
import org.objectweb.asm.tree.LineNumberNode;
import org.objectweb.asm.tree.LocalVariableNode;
import org.objectweb.asm.tree.MethodNode;
import org.objectweb.asm.tree.TryCatchBlockNode;
import org.objectweb.asm.util.Textifier;
import org.objectweb.asm.util.TraceClassVisitor;
import org.objectweb.asm.util.TraceMethodVisitor;

/**
 * Renders human-readable bytecode using the ASM {@link Textifier}.
 */
public final class BytecodePrinter {

	private static final int MAX_CLASS_TEXT = 4 * 1024 * 1024;

	private BytecodePrinter() {}

	/**
	 * A member of a class.
	 *
	 * @param name The name
	 * @param desc The descriptor
	 * @param access The access modifiers as source keywords
	 * @param signature A readable signature
	 * @param instructions The number of instructions (methods only)
	 * @param line The first source line, or -1 if unknown (methods only)
	 */
	public record Member(String name, String desc, String access, String signature, int instructions, int line) {}

	/**
	 * An overview of a class.
	 *
	 * @param path The archive entry
	 * @param name The internal class name
	 * @param javaVersion The Java version the class was compiled for
	 * @param access The access modifiers as source keywords
	 * @param superName The super class
	 * @param interfaces The implemented interfaces
	 * @param sourceFile The source file attribute, if present
	 * @param fields The fields
	 * @param methods The methods
	 */
	public record ClassView(String path, String name, String javaVersion, String access, String superName,
			List<String> interfaces, String sourceFile, List<Member> fields, List<Member> methods) {}

	/**
	 * A line of disassembly.
	 *
	 * @param insn The instruction index, or -1 for supplementary lines
	 * @param text The text
	 */
	public record Line(int insn, String text) {}

	/**
	 * The disassembly of a method.
	 *
	 * @param className The internal class name
	 * @param name The method name
	 * @param desc The method descriptor
	 * @param header A readable method header
	 * @param lines The disassembly
	 * @param highlight The instruction index to highlight, or -1
	 */
	public record MethodListing(String className, String name, String desc, String header, List<Line> lines, int highlight) {}

	/**
	 * Describes a class.
	 *
	 * @param entry The class
	 *
	 * @return The class overview
	 */
	public static ClassView describe(ClassEntry entry) {
		ClassNode node = ClassFiles.readNode(entry.bytes(), ThreatScanner.PARSE_FLAGS);
		List<Member> fields = new ArrayList<>();
		for (FieldNode field : node.fields)
			fields.add(new Member(field.name, field.desc, access(field.access, false),
					typeName(Type.getType(field.desc)) + ' ' + field.name, 0, -1));
		List<Member> methods = new ArrayList<>();
		for (MethodNode method : node.methods)
			methods.add(new Member(method.name, method.desc, access(method.access, true), signature(node.name, method),
					method.instructions.size(), firstLine(method)));
		return new ClassView(entry.path(), node.name, ClassFiles.javaVersion(entry.major()), classAccess(node.access),
				node.superName, List.copyOf(node.interfaces), node.sourceFile, fields, methods);
	}

	/**
	 * Disassembles one method.
	 *
	 * @param entry The class
	 *
	 * @param name The method name
	 *
	 * @param desc The method descriptor, or null to use the first method with the name
	 *
	 * @param highlight The instruction index to highlight, or -1
	 *
	 * @return The listing, or null if the method does not exist
	 */
	public static MethodListing method(ClassEntry entry, String name, String desc, int highlight) {
		ClassNode node = ClassFiles.readNode(entry.bytes(), ThreatScanner.PARSE_FLAGS);
		MethodNode method = null;
		for (MethodNode candidate : node.methods) {
			if (candidate.name.equals(name) && (desc == null || desc.isEmpty() || candidate.desc.equals(desc))) {
				method = candidate;
				break;
			}
		}
		if (method == null) return null;

		Textifier textifier = new Textifier();
		TraceMethodVisitor tracer = new TraceMethodVisitor(textifier);
		List<Line> lines = new ArrayList<>();
		int index = 0;
		for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; insn = insn.getNext(), index++) {
			int before = textifier.getText().size();
			insn.accept(tracer);
			String text = flatten(textifier.getText().subList(before, textifier.getText().size()));
			if (!text.isEmpty()) lines.add(new Line(index, text));
		}
		int before = textifier.getText().size();
		for (TryCatchBlockNode block : method.tryCatchBlocks)
			block.accept(tracer);
		if (method.localVariables != null)
			for (LocalVariableNode local : method.localVariables)
				local.accept(tracer);
		if ((method.access & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_NATIVE)) == 0)
			tracer.visitMaxs(method.maxStack, method.maxLocals);
		String trailer = flatten(textifier.getText().subList(before, textifier.getText().size()));
		if (!trailer.isEmpty()) {
			lines.add(new Line(-1, ""));
			for (String line : trailer.split("\n"))
				lines.add(new Line(-1, line));
		}
		if (lines.isEmpty()) lines.add(new Line(-1, "// no code (abstract or native method)"));
		return new MethodListing(node.name, method.name, method.desc, signature(node.name, method), lines, highlight);
	}

	/**
	 * Disassembles a whole class.
	 *
	 * @param entry The class
	 *
	 * @return The disassembly
	 */
	public static String classText(ClassEntry entry) {
		StringWriter writer = new StringWriter();
		ClassFiles.reader(entry.bytes()).accept(new TraceClassVisitor(new PrintWriter(writer)), ThreatScanner.PARSE_FLAGS);
		String text = writer.toString();
		return text.length() > MAX_CLASS_TEXT ? text.substring(0, MAX_CLASS_TEXT) + "\n// output truncated\n" : text;
	}

	/**
	 * Creates a readable method signature, e.g. {@code public static void main(java.lang.String[])}.
	 *
	 * @param owner The internal name of the declaring class
	 *
	 * @param method The method
	 *
	 * @return The signature
	 */
	static String signature(String owner, MethodNode method) {
		StringBuilder builder = new StringBuilder();
		String access = access(method.access, true);
		if (!access.isEmpty()) builder.append(access).append(' ');
		String name = method.name;
		try {
			Type type = Type.getMethodType(method.desc);
			if (name.equals("<init>")) {
				name = simpleName(owner);
			} else if (!name.equals("<clinit>")) {
				builder.append(typeName(type.getReturnType())).append(' ');
			}
			StringJoiner arguments = new StringJoiner(", ", "(", ")");
			for (Type argument : type.getArgumentTypes())
				arguments.add(typeName(argument));
			builder.append(name);
			if (!name.equals("<clinit>")) builder.append(arguments);
		} catch (RuntimeException e) {
			builder.append(name).append(method.desc);
		}
		return builder.toString();
	}

	private static String typeName(Type type) {
		String name = type.getClassName();
		return name.startsWith("java.lang.") && name.indexOf('.', 10) < 0 ? name.substring(10) : name;
	}

	private static String simpleName(String internalName) {
		String name = internalName.substring(internalName.lastIndexOf('/') + 1);
		return name.substring(name.lastIndexOf('$') + 1);
	}

	private static int firstLine(MethodNode method) {
		for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; insn = insn.getNext())
			if (insn instanceof LineNumberNode line) return line.line;
		return -1;
	}

	private static String classAccess(int access) {
		StringJoiner joiner = new StringJoiner(" ");
		if ((access & Opcodes.ACC_PUBLIC) != 0) joiner.add("public");
		if ((access & Opcodes.ACC_FINAL) != 0) joiner.add("final");
		if ((access & Opcodes.ACC_ABSTRACT) != 0 && (access & Opcodes.ACC_INTERFACE) == 0) joiner.add("abstract");
		if ((access & Opcodes.ACC_SYNTHETIC) != 0) joiner.add("synthetic");
		if ((access & Opcodes.ACC_ANNOTATION) != 0) joiner.add("@interface");
		else if ((access & Opcodes.ACC_INTERFACE) != 0) joiner.add("interface");
		else if ((access & Opcodes.ACC_ENUM) != 0) joiner.add("enum");
		else if ((access & Opcodes.ACC_MODULE) != 0) joiner.add("module");
		else if ((access & Opcodes.ACC_RECORD) != 0) joiner.add("record");
		else joiner.add("class");
		return joiner.toString();
	}

	private static String access(int access, boolean method) {
		StringJoiner joiner = new StringJoiner(" ");
		if ((access & Opcodes.ACC_PUBLIC) != 0) joiner.add("public");
		if ((access & Opcodes.ACC_PRIVATE) != 0) joiner.add("private");
		if ((access & Opcodes.ACC_PROTECTED) != 0) joiner.add("protected");
		if ((access & Opcodes.ACC_STATIC) != 0) joiner.add("static");
		if ((access & Opcodes.ACC_FINAL) != 0) joiner.add("final");
		if (method) {
			if ((access & Opcodes.ACC_SYNCHRONIZED) != 0) joiner.add("synchronized");
			if ((access & Opcodes.ACC_NATIVE) != 0) joiner.add("native");
			if ((access & Opcodes.ACC_ABSTRACT) != 0) joiner.add("abstract");
			if ((access & Opcodes.ACC_STRICT) != 0) joiner.add("strictfp");
			if ((access & Opcodes.ACC_BRIDGE) != 0) joiner.add("/* bridge */");
		} else {
			if ((access & Opcodes.ACC_VOLATILE) != 0) joiner.add("volatile");
			if ((access & Opcodes.ACC_TRANSIENT) != 0) joiner.add("transient");
		}
		if ((access & Opcodes.ACC_SYNTHETIC) != 0) joiner.add("/* synthetic */");
		return joiner.toString();
	}

	private static String flatten(List<?> text) {
		StringBuilder builder = new StringBuilder();
		append(builder, text);
		String result = builder.toString();
		int end = result.length();
		while (end > 0 && Character.isWhitespace(result.charAt(end - 1)))
			end--;
		return result.substring(0, end);
	}

	private static void append(StringBuilder builder, List<?> text) {
		for (Object part : text) {
			if (part instanceof List<?> nested) append(builder, nested);
			else builder.append(part);
		}
	}

}
