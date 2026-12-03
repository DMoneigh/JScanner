JScanner
========

Java Malware Defense Tool. JScanner inspects the bytecode of `.jar`, `.war`, `.ear`, `.zip` and `.class` files with
[ObjectWeb ASM](https://asm.ow2.io/) and reports calls to APIs that malware relies on (process execution, dynamic class
loading, native code, credential theft and more), **without ever running the code**.

Version 2 runs on **Java 25 (LTS)** with **ASM 9.11.1**. It reads class files compiled for any Java release from 1.1
to 28 and adds a web UI.

Quick start
-----------

```sh
npm start            # serves the WebAssembly build on $PORT (default 4545): scanning runs in the browser
npm run server       # builds if needed, then serves the Java web UI on $PORT (default 4545)
```

`npm start` runs `scripts/serve.mjs`, a dependency-free static server for the [WebAssembly build](#webassembly-build).
Nothing is uploaded: the scanner runs inside the browser tab. To host it anywhere else, use the
[static export](#static-export) in `export/`.

`npm run server` runs `scripts/launch.mjs`, which:

1. Finds a JDK 25+. It checks `JSCANNER_JAVA_HOME`, then `JAVA_HOME`, then `.tools/`, then `PATH`. If none is found it
   downloads Eclipse Temurin 25 into `.tools/`.
2. Builds `target/jscanner.jar` with the Maven wrapper whenever `src/` or `pom.xml` changed.
3. Starts `java -jar target/jscanner.jar --serve --port $PORT`.

Without Node.js:

```sh
./mvnw package                       # or mvnw.cmd on Windows; needs JDK 25+
java -jar target/jscanner.jar        # web UI + interactive command line
```

Web UI
------

Open the printed URL (e.g. http://localhost:4545/) and:

1. **Upload** an archive by dropping it on the page or clicking to browse.
2. **Pick threat profiles** (all are selected by default). Expand a profile to see exactly which APIs and strings it
   watches.
3. **Add custom rules** (optional): search the JDK's own classes (indexed from `jrt:/`) and pick methods, type any
   library class (e.g. `com.sun.jna.Native`), or add string fragments such as a domain name.
4. **Scan**. The report shows:
   - a risk score and verdict;
   - manifest and archive indicators (Java agents, `Add-Opens`, `Boot-Class-Path`, class files or jars hidden under
     other names, bundled executables, signed jars, suspicious entry paths and so on);
   - findings grouped by category, with each call site's class, method and line number.

   **Bytecode** opens a disassembly of a call site's method with the flagged instruction highlighted. **Export
   JSON** saves the full report.
5. **Classes tab**: browse every class in the archive, including classes inside nested jars, and disassemble any
   method or a whole class.

Uploaded files are held in memory only, are never executed, and are evicted least-recently-used first. By default the
server listens on loopback only, so files never leave the machine.

### What the scanner detects

* Direct calls, constructor calls, method references and lambdas (`invokedynamic` + `MethodHandle` constants), and
  `ConstantDynamic` bootstrap arguments.
* Calls made through subclasses or implementations, for example a class extending `ClassLoader` that calls
  `defineClass`, or `Runtime.getRuntime().exec(...)` reached through an interface.
* Class names hidden in string constants (e.g. `Class.forName("java.lang.Runtime")`).
* Stealer and C2 strings: browser credential stores, Discord tokens and webhooks, crypto wallets, Minecraft accounts,
  shell commands, paste sites and Telegram bot APIs.
* Nested archives (fat jars, Spring Boot `BOOT-INF/lib`, WAR `WEB-INF/lib`) and multi-release jars, with zip-bomb and
  depth limits.

Threat profiles live in [`src/com/jscanner/scan/threat-profiles.json`](src/com/jscanner/scan/threat-profiles.json).

Command line
------------

```
java -jar jscanner.jar                       web UI + interactive command line
java -jar jscanner.jar --serve               web UI only
java -jar jscanner.jar -gui                  also open the desktop (Swing) UI
java -jar jscanner.jar <command> [args...]   run one command and exit

  -p, --port <port>   web server port (default: $PORT or 4545)
  --host <address>    bind address (default: $JSCANNER_HOST or localhost; use 0.0.0.0 to expose on the network)
```

| Command | Description |
| --- | --- |
| `scan <archive> [--profiles a,b] [--json]` | Scan with all (or the given) threat profiles; `--json` prints the full report |
| `scan <archive> <pkg/Class> <methods>...` | Legacy scan for specific methods |
| `profiles [id]` | List threat profiles or show one profile's rules |
| `list <pkg/Class>` | List a JDK class's methods |
| `find <name>` | Find JDK classes |
| `inject <archive>` | Archive modification tool |
| `read <file>` / `date` / `gui` / `quit` | Utilities |

Example:

```sh
java -jar target/jscanner.jar scan suspicious-mod.jar
java -jar target/jscanner.jar scan app.war --profiles process-execution,network --json > report.json
```

HTTP API
--------

All endpoints return JSON. Errors look like `{"error": "...", "status": 404}`.

| Method & path | Description |
| --- | --- |
| `GET /api/info` | Versions (Java, ASM), runtime index status, limits |
| `GET /api/profiles` | Built-in threat profiles |
| `GET /api/runtime/classes?q=&limit=` | Search JDK classes |
| `GET /api/runtime/class?name=` | A JDK class and its methods |
| `GET /api/archives` | Archives held in memory |
| `POST /api/archives?name=app.jar` | Upload (raw bytes as the request body); returns a summary with an `id` |
| `GET` / `DELETE /api/archives/{id}` | Archive summary / remove it |
| `POST /api/archives/{id}/scan` | Body: `{"profiles": [...], "rules": [{"owner": "java.lang.Runtime", "methods": ["exec"]}], "strings": [...]}`; an empty body scans with every profile |
| `GET /api/archives/{id}/classes?q=` | Classes in the archive |
| `GET /api/archives/{id}/class?path=` | Fields and methods of one class |
| `GET /api/archives/{id}/bytecode?path=&method=&desc=&insn=` | Method disassembly (`insn` is highlighted); `&full=1` disassembles the whole class |
| `POST /scan` | Legacy endpoint: `{"pkg/Class": ["method"], "base64": ["<archive>"]}` |

Example:

```sh
curl --data-binary @app.jar "http://localhost:4545/api/archives?name=app.jar"
curl -X POST "http://localhost:4545/api/archives/<id>/scan"
```

Configuration
-------------

| Environment variable | Default | Purpose |
| --- | --- | --- |
| `PORT` | `4545` | Web server port |
| `JSCANNER_HOST` | `localhost` | Bind address (`localhost` listens on both 127.0.0.1 and ::1) |
| `JSCANNER_MAX_UPLOAD_MB` | `512` | Maximum upload size |
| `JSCANNER_STORE_MB` | `1024` | Memory budget for uploaded archives (at most 16 are kept) |
| `JSCANNER_JAVA_HOME` | | JDK used by `npm run server` |

WebAssembly build
-----------------

Emscripten compiles C and C++, not Java, so the scanning engine is **ported to C++20** (`wasm/src/`) and compiled to
WebAssembly. The port mirrors the Java code path by path: a zip reader with zip-bomb and nesting limits, a class-file
reader that follows ASM 9.11.1's `ClassReader` and `Textifier`, `ArchiveLoader`, `ThreatScanner`, the type hierarchy,
SHA-256, and an in-process copy of the HTTP API. Requests that the Java server would handle return the same JSON
from the engine.

* `index.html` at the project root loads the same UI (`src/com/jscanner/server/web/app.js`) plus
  `web/wasm-transport.js`. The transport sends API calls to a Web Worker (`web/worker.js`), which hosts the engine
  (`web/engine/jscanner.{mjs,wasm}`, about 0.7 MB). Opened files are streamed straight into WebAssembly memory.
* `web/engine/jdk-index.txt.gz` replaces the server's `jrt:/` scan. It holds the JDK class hierarchy and method names
  used for custom rules and subclass detection.
* Without a transport, `app.js` talks to the Java server as before.
* The legacy `POST /scan` endpoint and the environment variables above apply only to the Java server. The engine uses
  the same defaults: 512 MB per file, 16 archives, 1 GB in total.

The generated files in `web/engine/` are committed, so you only need to rebuild after changing `wasm/src/`:

```sh
npm run build:wasm                       # installs emsdk into .tools/emsdk if needed, then compiles wasm/src/*.cpp
node scripts/build-wasm.mjs --index      # also regenerates jdk-index.txt.gz (tools/JdkIndex.java, needs JDK 25+)
node scripts/build-wasm.mjs --debug      # -O0 with assertions
java tools/CaseTable.java wasm/src/case_table.inc   # regenerate the Unicode lower-case table (String.toLowerCase)
```

`npm run test:wasm [archives...]` checks parity. It starts the Java server, sends every API request (summary, scans
with every profile and with custom rules, class views, method and full-class disassembly) to both engines, and
compares the JSON. By default it uses `target/sample/*`, `target/jscanner.jar` and the Maven library jars.

### Static export

`export/` is a self-contained copy of the WebAssembly app: six files, about 2 MB, with no server code and no build
step. Use it in either of two ways:

* copy the folder to any static web host (GitHub Pages, Netlify, S3, nginx, `python -m http.server`, …);
* open `export/index.html` straight from disk. This works offline.

Browsers do not load ES modules, module workers or `fetch()` on `file://` pages, so the export uses classic scripts
only:

* `jscanner-engine.js` carries the Web Worker's source (the Emscripten glue, `engine-host.js` and `worker.js`)
  together with the WebAssembly binary and the JDK index as base64.
* `wasm-transport.js` starts the worker from a Blob.

`npm run build:wasm` refreshes the export automatically. After changing only the UI (`index.html`, `web/*.js` or
`src/com/jscanner/server/web/`), run:

```sh
npm run export                # regenerate export/
node scripts/export.mjs dist  # or write the export to another folder
```

`npm start` also serves the export at http://localhost:4545/export/.

Building
--------

* Java 25 (`--release 25`); it also runs on newer JDKs.
* Dependencies: ASM 9.11.1 (`asm`, `asm-tree`, `asm-util`) and Gson. `mvn package` shades them into
  `target/jscanner.jar`.
* Eclipse: import as an existing Maven project.

Website
=======
https://jscanner.jcsc-llc.com

Log
===
Log - https://docs.google.com/document/d/1LX4xJedh_2-_KfrnX1CWq3_oOC1L3nc5rFstMItsrjA/edit

JavaOne Presentation
====================
Link - https://events.rainfocus.com/oow15/catalog/oracle.jsp?event=javaone&search=Desmond%20Jackson&search.event=javaoneEvent&search.javaonetrack=javaClientsAndUserInterfaces

Google Science Fair Project
===========================
Link - https://www.googlesciencefair.com/projects/en/2015/225a96c56d89e4979a03c2e21800355c1615b749f0c5015c8e3511c7d3aa97fd
