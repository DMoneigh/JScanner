import java.io.BufferedWriter;
import java.io.IOException;
import java.io.OutputStreamWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.Deflater;
import java.util.zip.GZIPOutputStream;

import com.jscanner.scan.RuntimeIndex;

/**
 * Writes the Java runtime class index for the WebAssembly build (browsers have no jrt:/ file system).
 *
 * <pre>java -cp target/jscanner.jar tools/JdkIndex.java web/engine/jdk-index.txt.gz</pre>
 *
 * One line per class: name, module, access (hex), super name, interfaces and method names, separated by tabs (lists
 * are comma separated).
 */
public class JdkIndex {

	public static void main(String[] args) throws IOException {
		Path output = Path.of(args.length > 0 ? args[0] : "web/engine/jdk-index.txt.gz");
		if (output.getParent() != null) Files.createDirectories(output.getParent());
		RuntimeIndex index = RuntimeIndex.get();
		int count = 0;
		try (var gzip = new GZIPOutputStream(Files.newOutputStream(output), 64 * 1024) {
			{
				def.setLevel(Deflater.BEST_COMPRESSION);
			}
		}; BufferedWriter out = new BufferedWriter(new OutputStreamWriter(gzip, StandardCharsets.UTF_8))) {
			for (String name : index.asMap().keySet()) {
				RuntimeIndex.RuntimeClass runtimeClass = index.find(name);
				if (runtimeClass == null) continue;
				out.write(runtimeClass.name());
				out.write('\t');
				out.write(runtimeClass.module());
				out.write('\t');
				out.write(Integer.toHexString(runtimeClass.access()));
				out.write('\t');
				out.write(runtimeClass.superName() == null ? "" : runtimeClass.superName());
				out.write('\t');
				out.write(String.join(",", runtimeClass.interfaces()));
				out.write('\t');
				out.write(String.join(",", runtimeClass.methods()));
				out.write('\n');
				count++;
			}
		}
		System.out.println("Wrote " + count + " runtime classes (Java " + Runtime.version() + ") to " + output);
	}

}
