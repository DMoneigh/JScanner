#!/usr/bin/env node
// JScanner launcher: locates (or downloads) a JDK 25+, builds the fat jar with the
// Maven wrapper when sources changed, then starts the web UI on $PORT.
//
//   npm start                 build if needed, then serve on $PORT (default 4545)
//   npm run build             build only
//   node scripts/launch.mjs --jdk-only   just make sure a JDK is available

import { spawn, spawnSync } from 'node:child_process';
import { createWriteStream, existsSync, mkdirSync, readdirSync, rmSync, statSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { Readable } from 'node:stream';
import { pipeline } from 'node:stream/promises';
import { fileURLToPath } from 'node:url';

const REQUIRED_JAVA = 25;
const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const TOOLS = join(ROOT, '.tools');
const JAR = join(ROOT, 'target', 'jscanner.jar');
const IS_WIN = process.platform === 'win32';
const EXE = IS_WIN ? '.exe' : '';

const args = new Set(process.argv.slice(2));
const log = (msg) => console.log(`[jscanner] ${msg}`);

function javaVersionOf(javaHome) {
	const java = join(javaHome, 'bin', 'java' + EXE);
	const javac = join(javaHome, 'bin', 'javac' + EXE);
	if (!existsSync(java) || !existsSync(javac)) return 0;
	const out = spawnSync(java, ['-version'], { encoding: 'utf8' });
	const text = `${out.stderr ?? ''}${out.stdout ?? ''}`;
	const match = text.match(/version "(\d+)/);
	return match ? Number(match[1]) : 0;
}

function javaHomeFromPath() {
	const out = spawnSync('java', ['-XshowSettings:properties', '-version'], { encoding: 'utf8' });
	if (out.error) return null;
	const match = `${out.stderr ?? ''}`.match(/java\.home = (.+)/);
	return match ? match[1].trim() : null;
}

function bundledJdks() {
	if (!existsSync(TOOLS)) return [];
	return readdirSync(TOOLS)
		.filter((name) => name.startsWith('jdk') && statSync(join(TOOLS, name)).isDirectory())
		.map((name) => {
			const home = join(TOOLS, name);
			const macHome = join(home, 'Contents', 'Home');
			return existsSync(macHome) ? macHome : home;
		});
}

function findJdk() {
	const candidates = [
		process.env.JSCANNER_JAVA_HOME,
		process.env.JAVA_HOME,
		...bundledJdks(),
		javaHomeFromPath(),
	].filter(Boolean);
	for (const home of candidates) {
		const version = javaVersionOf(home);
		if (version >= REQUIRED_JAVA) return { home, version };
	}
	return null;
}

async function downloadJdk() {
	const os = { win32: 'windows', darwin: 'mac', linux: 'linux' }[process.platform];
	const arch = { x64: 'x64', arm64: 'aarch64' }[process.arch];
	if (!os || !arch) {
		throw new Error(`No automatic JDK download for ${process.platform}/${process.arch}; install JDK ${REQUIRED_JAVA}+ and set JAVA_HOME.`);
	}
	const url = `https://api.adoptium.net/v3/binary/latest/${REQUIRED_JAVA}/ga/${os}/${arch}/jdk/hotspot/normal/eclipse`;
	mkdirSync(TOOLS, { recursive: true });
	const archive = join(TOOLS, IS_WIN ? 'jdk-download.zip' : 'jdk-download.tar.gz');
	log(`JDK ${REQUIRED_JAVA}+ not found - downloading Eclipse Temurin ${REQUIRED_JAVA} into .tools/ (one time, ~150 MB)...`);
	const response = await fetch(url, { redirect: 'follow' });
	if (!response.ok) throw new Error(`JDK download failed: HTTP ${response.status}`);
	await pipeline(Readable.fromWeb(response.body), createWriteStream(archive));
	log('Extracting JDK...');
	let result = spawnSync('tar', [IS_WIN ? '-xf' : '-xzf', archive, '-C', TOOLS], { stdio: 'inherit' });
	if (result.status !== 0 && IS_WIN) {
		result = spawnSync('powershell', ['-NoProfile', '-Command',
			`Expand-Archive -LiteralPath '${archive.replace(/'/g, "''")}' -DestinationPath '${TOOLS.replace(/'/g, "''")}' -Force`],
			{ stdio: 'inherit' });
	}
	if (result.status !== 0) throw new Error('Unable to extract the JDK archive.');
	rmSync(archive, { force: true });
	const jdk = findJdk();
	if (!jdk) throw new Error('JDK was downloaded but could not be located.');
	return jdk;
}

function newestMtime(path) {
	const stats = statSync(path);
	if (!stats.isDirectory()) return stats.mtimeMs;
	let newest = stats.mtimeMs;
	for (const entry of readdirSync(path)) newest = Math.max(newest, newestMtime(join(path, entry)));
	return newest;
}

function needsBuild() {
	if (!existsSync(JAR)) return true;
	const jarTime = statSync(JAR).mtimeMs;
	return newestMtime(join(ROOT, 'src')) > jarTime || statSync(join(ROOT, 'pom.xml')).mtimeMs > jarTime;
}

function build(jdk) {
	log(`Building with JDK ${jdk.version}...`);
	const env = { ...process.env, JAVA_HOME: jdk.home };
	const mvnArgs = ['-q', '-B', '-DskipTests', 'package'];
	const result = IS_WIN
		? spawnSync('cmd.exe', ['/d', '/c', 'mvnw.cmd', ...mvnArgs], { cwd: ROOT, env, stdio: 'inherit' })
		: spawnSync(join(ROOT, 'mvnw'), mvnArgs, { cwd: ROOT, env, stdio: 'inherit' });
	if (result.status !== 0) throw new Error(`Maven build failed (exit ${result.status}).`);
}

async function main() {
	const jdk = findJdk() ?? await downloadJdk();
	log(`Using JDK ${jdk.version} at ${jdk.home}`);
	if (args.has('--jdk-only')) return;

	if (args.has('--build-only') || args.has('--rebuild') || needsBuild()) build(jdk);
	else log('Build is up to date.');
	if (args.has('--build-only')) return;

	const port = process.env.PORT || '4545';
	// HOST is often preset to the machine name, so only an explicit JSCANNER_HOST changes the loopback default.
	const host = process.env.JSCANNER_HOST || 'localhost';
	const child = spawn(join(jdk.home, 'bin', 'java' + EXE),
		['-jar', JAR, '--serve', '--port', port, '--host', host],
		{ cwd: ROOT, stdio: 'inherit' });
	for (const signal of ['SIGINT', 'SIGTERM']) process.on(signal, () => child.kill(signal));
	child.on('exit', (code) => process.exit(code ?? 0));
}

main().catch((error) => {
	console.error(`[jscanner] ${error.message}`);
	process.exit(1);
});
