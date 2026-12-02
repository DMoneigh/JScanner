// JScanner web UI. Plain ES modules, no dependencies. Untrusted data (archive contents, scan results)
// is only ever inserted with textContent, never as HTML.

const SEVERITIES = ['info', 'low', 'medium', 'high', 'critical'];
const KIND_LABELS = {
	call: 'call',
	'method-reference': 'method reference',
	bootstrap: 'invokedynamic bootstrap',
	'method-handle': 'method handle',
	string: 'string constant',
};
const VERDICTS = {
	clean: 'No threats were found by the selected profiles.',
	low: 'Minor findings that are common in legitimate software.',
	medium: 'Review recommended: the archive uses several sensitive capabilities.',
	high: 'Suspicious: the archive uses capabilities that malware commonly abuses.',
	critical: 'Dangerous: treat this archive as malicious until proven otherwise.',
};
const STORAGE = { profiles: 'jscanner.profiles', custom: 'jscanner.custom', archive: 'jscanner.archive' };
// Set by web/wasm-transport.js when the API is served in the browser by the WebAssembly engine instead of the server.
const transport = globalThis.JScannerTransport ?? null;

const $ = (selector, root = document) => root.querySelector(selector);

const state = {
	info: null,
	profiles: [],
	selected: new Set(),
	custom: loadJson(STORAGE.custom, { rules: [], strings: [] }),
	archive: null,
	report: null,
	filter: '',
	minSeverity: 'info',
	activeClass: null,
	drawerText: '',
	scanning: false,
};

// ---------------------------------------------------------------- helpers

function h(tag, props, ...children) {
	const element = document.createElement(tag);
	if (props) {
		for (const [key, value] of Object.entries(props)) {
			if (value === null || value === undefined || value === false) continue;
			if (key === 'class') element.className = value;
			else if (key === 'text') element.textContent = value;
			else if (key.startsWith('on')) element.addEventListener(key.slice(2), value);
			else if (key === 'dataset') Object.assign(element.dataset, value);
			else element.setAttribute(key, value === true ? '' : String(value));
		}
	}
	for (const child of children.flat()) {
		if (child === null || child === undefined || child === false) continue;
		element.append(child instanceof Node ? child : String(child));
	}
	return element;
}

function loadJson(key, fallback) {
	try {
		const value = JSON.parse(localStorage.getItem(key));
		return value ?? fallback;
	} catch {
		return fallback;
	}
}

function saveJson(key, value) {
	try {
		localStorage.setItem(key, JSON.stringify(value));
	} catch {
		// Storage may be unavailable (private mode or sandboxed frames).
	}
}

async function api(path, options = {}) {
	const init = { ...options, headers: { Accept: 'application/json', ...(options.headers || {}) } };
	if (typeof init.body === 'string') init.headers['Content-Type'] = 'application/json';
	const response = await (transport ? transport.fetch(path, init) : fetch(path, init));
	if (response.status === 204) return null;
	const text = await response.text();
	let data = null;
	try {
		data = text ? JSON.parse(text) : null;
	} catch {
		data = null;
	}
	if (!response.ok) {
		const error = new Error(data?.error || `${response.status} ${response.statusText}`);
		error.status = response.status;
		throw error;
	}
	return data;
}

const dotted = (name) => (name || '').replaceAll('/', '.');

function simpleName(name) {
	const dot = dotted(name);
	return dot.slice(dot.lastIndexOf('.') + 1);
}

function formatBytes(bytes) {
	if (!Number.isFinite(bytes)) return '';
	const units = ['B', 'KB', 'MB', 'GB'];
	let value = bytes;
	let unit = 0;
	while (value >= 1024 && unit < units.length - 1) {
		value /= 1024;
		unit++;
	}
	return `${value.toFixed(value >= 10 || unit === 0 ? 0 : 1)} ${units[unit]}`;
}

const formatNumber = (value) => Number(value || 0).toLocaleString();

function debounce(fn, delay) {
	let timer;
	return (...args) => {
		clearTimeout(timer);
		timer = setTimeout(() => fn(...args), delay);
	};
}

let toastTimer;
function toast(message, error = false) {
	const element = $('#toast');
	element.textContent = message;
	element.classList.toggle('error', error);
	element.hidden = false;
	clearTimeout(toastTimer);
	toastTimer = setTimeout(() => (element.hidden = true), error ? 6000 : 3000);
}

async function copyText(text) {
	try {
		await navigator.clipboard.writeText(text);
	} catch {
		const area = h('textarea', { class: 'visually-hidden' });
		area.value = text;
		document.body.append(area);
		area.select();
		document.execCommand('copy');
		area.remove();
	}
	toast('Copied to clipboard');
}

function severityBadge(severity) {
	return h('span', { class: `sev ${severity}`, text: severity });
}

// ---------------------------------------------------------------- environment

async function loadInfo() {
	try {
		state.info = await api('api/info');
	} catch (error) {
		$('#env').replaceChildren(h('span', { class: 'chip', text: `${transport ? 'Engine' : 'Server'} unavailable: ${error.message}` }));
		setTimeout(loadInfo, 3000);
		return;
	}
	const info = state.info;
	const runtime = info.runtimeIndex;
	$('#env').replaceChildren(
		info.engine
			? h('span', { class: 'chip', title: `${info.engine.compiler} · runs in this browser tab` }, 'Engine ', h('b', { text: info.engine.name }))
			: h('span', { class: 'chip', title: `${info.java.vendor} · ${info.java.vm}` }, 'Java ', h('b', { text: info.java.version })),
		h('span', { class: 'chip', title: `Reads class files up to ${info.asm.newestClassFile}` }, 'ObjectWeb ASM ', h('b', { text: info.asm.version })),
		runtime.ready
			? h('span', { class: 'chip ok', title: `Indexed in ${runtime.buildMillis} ms` }, h('b', { text: formatNumber(runtime.classes) }), ' JDK classes indexed')
			: h('span', { class: 'chip wait', text: 'Indexing JDK classes…' }),
	);
	$('#max-upload').textContent = `· up to ${formatBytes(info.maxUploadBytes)}`;
	$('#footer-version').textContent = `JScanner ${info.version}`;
	if (!runtime.ready) setTimeout(loadInfo, 1000);
}

// ---------------------------------------------------------------- profiles

async function loadProfiles() {
	try {
		state.profiles = await api('api/profiles');
	} catch (error) {
		$('#profiles').replaceChildren(h('li', { class: 'muted', text: `Could not load profiles: ${error.message}` }));
		return;
	}
	const stored = loadJson(STORAGE.profiles, null);
	const ids = new Set(state.profiles.map((profile) => profile.id));
	state.selected = new Set(Array.isArray(stored) ? stored.filter((id) => ids.has(id)) : ids);
	renderProfiles();
}

function renderProfiles() {
	const list = $('#profiles');
	list.replaceChildren(...state.profiles.map((profile) => {
		const checkbox = h('input', { type: 'checkbox', id: `profile-${profile.id}` });
		checkbox.checked = state.selected.has(profile.id);
		checkbox.addEventListener('change', () => {
			if (checkbox.checked) state.selected.add(profile.id);
			else state.selected.delete(profile.id);
			saveJson(STORAGE.profiles, [...state.selected]);
			updateScanButton();
		});
		const details = h('div', { class: 'profile-details', hidden: true },
			h('p', { text: profile.description }),
			h('ul', null,
				profile.rules.map((rule) => h('li', null, h('code', { text: dotted(rule.owner) }),
					rule.methods.length ? ` ${rule.methods.join(', ')}` : ' (any method)')),
				(profile.strings || []).map((value) => h('li', null, h('code', { text: `"${value}"` })))),
		);
		const expand = h('button', { type: 'button', class: 'expand', 'aria-expanded': 'false', 'aria-label': `Show ${profile.name} details`, text: '▸' });
		expand.addEventListener('click', () => {
			const open = details.hidden;
			details.hidden = !open;
			expand.setAttribute('aria-expanded', String(open));
		});
		const count = profile.rules.length + (profile.strings || []).length;
		return h('li', { class: 'profile' },
			h('div', { class: 'profile-row' },
				h('label', { for: checkbox.id, title: profile.description }, checkbox, h('span', { class: 'name', text: profile.name })),
				h('span', { class: 'badge', title: `${count} rules`, text: count }),
				severityBadge(profile.severity),
				expand),
			details);
	}));
	updateScanButton();
}

function setAllProfiles(selected) {
	state.selected = new Set(selected ? state.profiles.map((profile) => profile.id) : []);
	saveJson(STORAGE.profiles, [...state.selected]);
	renderProfiles();
}

// ---------------------------------------------------------------- custom rules

function saveCustom() {
	saveJson(STORAGE.custom, state.custom);
	renderCustom();
	updateScanButton();
}

function renderCustom() {
	const chips = [];
	state.custom.rules.forEach((rule, index) => {
		const label = rule.methods.length ? `${simpleName(rule.owner)}#${rule.methods.join(',')}` : `${simpleName(rule.owner)} (any method)`;
		chips.push(h('li', { title: `${dotted(rule.owner)} ${rule.methods.join(', ') || '(any method)'}` },
			h('span', { text: label }),
			h('button', { type: 'button', 'aria-label': `Remove ${label}`, text: '×', onclick: () => {
				state.custom.rules.splice(index, 1);
				saveCustom();
			} })));
	});
	state.custom.strings.forEach((value, index) => {
		chips.push(h('li', { title: `String constants containing "${value}"` },
			h('span', { text: `"${value}"` }),
			h('button', { type: 'button', 'aria-label': `Remove "${value}"`, text: '×', onclick: () => {
				state.custom.strings.splice(index, 1);
				saveCustom();
			} })));
	});
	$('#custom-rules').replaceChildren(...chips);
}

function addRule(owner, methods) {
	const internal = owner.trim().replace(/\.class$/, '').replaceAll('.', '/');
	if (!internal) return;
	const existing = state.custom.rules.find((rule) => rule.owner === internal);
	if (existing) {
		existing.methods = existing.methods.length === 0 || methods.length === 0 ? [] : [...new Set([...existing.methods, ...methods])];
	} else {
		state.custom.rules.push({ owner: internal, methods: [...methods] });
	}
	saveCustom();
	toast(`Watching ${dotted(internal)}`);
}

const suggestionState = { items: [], index: -1 };

const searchClasses = debounce(async (query) => {
	const list = $('#class-suggestions');
	if (!query.trim()) {
		list.hidden = true;
		return;
	}
	let results = [];
	try {
		results = await api(`api/runtime/classes?q=${encodeURIComponent(query)}&limit=12`);
	} catch (error) {
		toast(error.message, true);
	}
	if ($('#class-search').value !== query) return;
	const items = results.map((item) => ({ kind: 'runtime', name: item.name, module: item.module, isPublic: item.public }));
	const typed = query.trim().replace(/\.class$/, '').replaceAll('.', '/');
	if (/^[\w$]+(\/[\w$]+)+$/.test(typed) && !results.some((item) => item.name === typed)) items.push({ kind: 'manual', name: typed });
	suggestionState.items = items;
	suggestionState.index = items.length ? 0 : -1;
	renderSuggestions();
}, 180);

function renderSuggestions() {
	const list = $('#class-suggestions');
	if (!suggestionState.items.length) {
		list.replaceChildren(h('li', { class: 'muted', text: 'No matching JDK classes. Type a fully qualified name to watch a library class.' }));
		list.hidden = false;
		return;
	}
	list.replaceChildren(...suggestionState.items.map((item, index) => h('li', {
		role: 'option',
		'aria-selected': String(index === suggestionState.index),
		onmousedown: (event) => {
			event.preventDefault();
			chooseSuggestion(index);
		},
	},
	item.kind === 'manual'
		? [h('span', { class: 'mono', text: `Watch ${dotted(item.name)}` }), h('span', { class: 'muted small', text: 'library class' })]
		: [h('span', { class: 'mono', text: dotted(item.name) }), h('span', { class: 'muted small', text: item.module })])));
	list.hidden = false;
}

async function chooseSuggestion(index) {
	const item = suggestionState.items[index];
	if (!item) return;
	$('#class-suggestions').hidden = true;
	$('#class-search').value = '';
	if (item.kind === 'manual') {
		renderMethodPicker({ name: item.name, methods: null });
		return;
	}
	try {
		renderMethodPicker(await api(`api/runtime/class?name=${encodeURIComponent(item.name)}`));
	} catch (error) {
		toast(error.message, true);
	}
}

function renderMethodPicker(runtimeClass) {
	const picker = $('#method-picker');
	const any = h('input', { type: 'checkbox' });
	any.checked = true;
	const close = () => {
		picker.hidden = true;
		picker.replaceChildren();
	};
	let body;
	let selectedMethods;
	if (runtimeClass.methods) {
		const boxes = runtimeClass.methods.map((method) => {
			const box = h('input', { type: 'checkbox', value: method });
			box.disabled = true;
			return box;
		});
		const filter = h('input', { type: 'search', placeholder: `Filter ${runtimeClass.methods.length} methods…` });
		const rows = boxes.map((box) => h('label', null, box, box.value));
		filter.addEventListener('input', () => {
			const query = filter.value.toLowerCase();
			rows.forEach((row, i) => (row.hidden = !boxes[i].value.toLowerCase().includes(query)));
		});
		any.addEventListener('change', () => boxes.forEach((box) => (box.disabled = any.checked)));
		body = [filter, h('div', { class: 'method-list' }, rows)];
		selectedMethods = () => boxes.filter((box) => box.checked).map((box) => box.value);
	} else {
		const input = h('input', { type: 'text', placeholder: 'Method names, comma separated' });
		input.disabled = true;
		any.addEventListener('change', () => (input.disabled = any.checked));
		body = [input];
		selectedMethods = () => input.value.split(',').map((value) => value.trim()).filter(Boolean);
	}
	const add = h('button', { type: 'button', class: 'secondary', text: 'Add rule', onclick: () => {
		const methods = any.checked ? [] : selectedMethods();
		if (!any.checked && methods.length === 0) {
			toast('Select at least one method or "Any method"', true);
			return;
		}
		addRule(runtimeClass.name, methods);
		close();
	} });
	picker.replaceChildren(
		h('header', null, h('strong', { text: dotted(runtimeClass.name) }),
			h('button', { type: 'button', class: 'icon', 'aria-label': 'Close', text: '✕', onclick: close })),
		h('label', null, any, ' Any method'),
		...body,
		h('div', { class: 'method-actions' }, add));
	picker.hidden = false;
}

// ---------------------------------------------------------------- archives

function setArchive(summary, { keepReport = false } = {}) {
	state.archive = summary;
	if (summary) sessionStorage.setItem(STORAGE.archive, summary.id);
	else sessionStorage.removeItem(STORAGE.archive);
	if (!keepReport) {
		state.report = null;
		renderReport();
	}
	state.activeClass = null;
	$('#class-detail').replaceChildren(h('p', { class: 'muted', text: 'Select a class to see its fields and methods.' }));
	$('#class-filter').value = '';
	$('#tab-classes').disabled = !summary;
	if (!summary) selectTab('findings');
	else if (!$('#panel-classes').hidden) loadClasses();
	renderSummary();
	updateScanButton();
}

function renderSummary() {
	const container = $('#archive-summary');
	const archive = state.archive;
	if (!archive) {
		container.replaceChildren();
		return;
	}
	const versions = Object.entries(archive.javaVersions || {}).map(([version, count]) =>
		h('span', { class: 'badge', title: `${count} classes`, text: `${version} ×${count}` }));
	const rows = [
		['Type', `${archive.type.toUpperCase()} · ${formatBytes(archive.size)}`],
		['Classes', `${formatNumber(archive.classCount)} classes · ${formatNumber(archive.resourceCount)} other files`],
	];
	if (versions.length) rows.push(['Compiled for', h('span', { class: 'tags' }, versions)]);
	if (archive.manifest?.mainClass) rows.push(['Main-Class', h('code', { class: 'mono', text: archive.manifest.mainClass })]);
	if (archive.nestedArchives?.length) rows.push(['Nested', `${archive.nestedArchives.length} archive${archive.nestedArchives.length === 1 ? '' : 's'}`]);
	if (archive.manifest?.signed) rows.push(['Signed', 'Yes (signature not verified)']);
	if (archive.errorCount) rows.push(['Warnings', `${archive.errorCount} entries could not be read`]);
	rows.push(['SHA-256', h('span', { class: 'hash' },
		h('code', { title: archive.sha256, text: archive.sha256 }),
		h('button', { type: 'button', class: 'link', text: 'Copy', onclick: () => copyText(archive.sha256) }))]);

	container.replaceChildren(h('div', { class: 'summary' },
		h('div', { class: 'summary-title' },
			h('strong', { text: archive.name }),
			h('button', { type: 'button', class: 'link', text: 'Remove', onclick: removeArchive })),
		h('dl', { class: 'kv' }, rows.flatMap(([key, value]) => [h('dt', { text: key }), h('dd', null, value)]))));
}

async function removeArchive() {
	const archive = state.archive;
	if (!archive) return;
	try {
		await api(`api/archives/${encodeURIComponent(archive.id)}`, { method: 'DELETE' });
	} catch {
		// Already gone.
	}
	setArchive(null);
	loadRecent();
}

async function loadRecent() {
	let archives = [];
	try {
		archives = await api('api/archives');
	} catch {
		return;
	}
	const select = $('#recent-select');
	const others = archives.filter((archive) => archive.id !== state.archive?.id);
	$('#recent').hidden = others.length === 0;
	select.replaceChildren(h('option', { value: '', text: `${others.length} other archive${others.length === 1 ? '' : 's'} in memory…` }),
		...others.map((archive) => h('option', { value: archive.id, text: `${archive.name} (${formatBytes(archive.size)})` })));
	select.onchange = () => {
		const chosen = archives.find((archive) => archive.id === select.value);
		if (chosen) {
			setArchive(chosen);
			loadRecent();
		}
	};
}

async function restoreArchive() {
	const id = sessionStorage.getItem(STORAGE.archive);
	if (!id) return;
	try {
		setArchive(await api(`api/archives/${encodeURIComponent(id)}`));
	} catch {
		sessionStorage.removeItem(STORAGE.archive);
	}
}

function upload(file) {
	if (!file) return;
	if (state.info && file.size > state.info.maxUploadBytes) {
		toast(`${file.name} is larger than the ${formatBytes(state.info.maxUploadBytes)} upload limit`, true);
		return;
	}
	const progress = $('#upload-progress');
	const bar = $('#upload-bar');
	const label = $('#upload-label');
	const verb = transport ? 'Loading' : 'Uploading';
	progress.hidden = false;
	bar.parentElement.classList.remove('indeterminate');
	bar.style.width = '0%';
	label.textContent = `${verb} ${file.name}…`;

	const onProgress = (loaded, total) => {
		const percent = total ? Math.round((loaded / total) * 100) : 100;
		bar.style.width = `${percent}%`;
		label.textContent = percent < 100 ? `${verb} ${file.name}… ${percent}%` : 'Reading archive…';
		if (percent >= 100) bar.parentElement.classList.add('indeterminate');
	};
	const finish = (status, text) => {
		progress.hidden = true;
		let data = null;
		try {
			data = JSON.parse(text);
		} catch {
			data = null;
		}
		if (status !== 201 || !data) {
			toast(data?.error || `Upload failed (${status})`, true);
			return;
		}
		setArchive(data);
		loadRecent();
		if (canScan()) scan();
	};
	const url = `api/archives?name=${encodeURIComponent(file.name)}`;

	if (transport) {
		transport.upload(url, file, onProgress).then(({ status, text }) => finish(status, text), (error) => {
			progress.hidden = true;
			toast(`Could not read ${file.name}: ${error.message}`, true);
		});
		return;
	}
	const request = new XMLHttpRequest();
	request.open('POST', url);
	request.setRequestHeader('Content-Type', 'application/octet-stream');
	request.upload.addEventListener('progress', (event) => {
		if (event.lengthComputable) onProgress(event.loaded, event.total);
	});
	request.addEventListener('load', () => finish(request.status, request.responseText));
	request.addEventListener('error', () => {
		progress.hidden = true;
		toast('Upload failed: the server could not be reached', true);
	});
	request.send(file);
}

// ---------------------------------------------------------------- scanning

function canScan() {
	return Boolean(state.archive) && (state.selected.size > 0 || state.custom.rules.length > 0 || state.custom.strings.length > 0);
}

function updateScanButton() {
	const button = $('#scan-button');
	button.disabled = state.scanning || !canScan();
	if (state.scanning) return;
	button.textContent = !state.archive ? 'Upload an archive to scan'
		: canScan() ? `Scan ${state.archive.name}` : 'Select a threat profile or rule';
}

async function scan() {
	if (!canScan() || state.scanning) return;
	const archive = state.archive;
	const button = $('#scan-button');
	state.scanning = true;
	button.disabled = true;
	button.replaceChildren(h('span', { class: 'spinner' }), ' Scanning…');
	try {
		const report = await api(`api/archives/${encodeURIComponent(archive.id)}/scan`, {
			method: 'POST',
			body: JSON.stringify({ profiles: [...state.selected], rules: state.custom.rules, strings: state.custom.strings }),
		});
		if (state.archive?.id === archive.id) {
			state.report = report;
			renderReport();
			selectTab('findings');
		}
	} catch (error) {
		if (error.status === 404) {
			setArchive(null);
			loadRecent();
		}
		toast(error.message, true);
	} finally {
		state.scanning = false;
		updateScanButton();
	}
}

function renderReport() {
	const report = state.report;
	const container = $('#findings');
	$('#findings-empty').hidden = Boolean(report);
	container.hidden = !report;
	if (!report) {
		container.replaceChildren();
		return;
	}
	const gauge = h('div', { class: 'gauge', role: 'img', 'aria-label': `Risk score ${report.risk.score} of 100, ${report.risk.level}` },
		h('div', null, h('strong', { text: report.risk.score }), h('span', { text: report.risk.level })));
	gauge.style.setProperty('--score', report.risk.score);
	gauge.style.setProperty('--level', `var(--${report.risk.level === 'clean' ? 'clean' : report.risk.level})`);

	const stats = [
		[report.stats.findings, 'findings'],
		[report.stats.apis, 'flagged APIs'],
		[report.categories.length, 'categories'],
		[report.stats.classes, 'classes'],
		[report.stats.methods, 'methods'],
		[report.stats.instructions, 'instructions'],
		[`${report.durationMs} ms`, 'scan time'],
	];

	const overview = h('section', { class: 'card overview' },
		gauge,
		h('div', null,
			h('h2', { text: report.archive.name }),
			h('p', { class: 'verdict', text: VERDICTS[report.risk.level] || '' }),
			h('div', { class: 'stats' }, stats.map(([value, label]) =>
				h('div', { class: 'stat' }, h('b', { text: typeof value === 'number' ? formatNumber(value) : value }), h('span', { text: label })))),
			h('div', { class: 'report-actions' },
				h('button', { type: 'button', class: 'secondary small', text: 'Export JSON', onclick: exportReport }),
				h('button', { type: 'button', class: 'secondary small', text: 'Copy summary', onclick: () => copyText(textSummary(report)) }),
				report.stats.failedClasses ? h('span', { class: 'badge', text: `${report.stats.failedClasses} classes could not be parsed` }) : null)));

	const sections = [overview];
	if (report.indicators.length) {
		sections.push(h('section', { class: 'card' },
			h('h3', { class: 'section-title', text: 'Archive indicators' }),
			h('ul', { class: 'indicators' }, report.indicators.map((indicator) => h('li', null,
				severityBadge(indicator.severity),
				h('strong', { text: indicator.count > 1 ? `${indicator.title} (${indicator.count})` : indicator.title }),
				indicator.detail ? h('span', { class: 'detail', text: indicator.detail }) : null,
				indicator.examples?.length ? h('span', { class: 'examples', text: indicator.examples.join('\n') }) : null)))));
	}
	if (report.categories.length) {
		const filter = h('input', { type: 'search', placeholder: 'Filter findings by class, method or API…', value: state.filter });
		filter.addEventListener('input', debounce(() => {
			state.filter = filter.value;
			renderCategories();
		}, 120));
		const severity = h('select', { 'aria-label': 'Minimum severity' },
			SEVERITIES.map((level) => h('option', { value: level, text: level === 'info' ? 'All severities' : `${level} and above` })));
		severity.value = state.minSeverity;
		severity.addEventListener('change', () => {
			state.minSeverity = severity.value;
			renderCategories();
		});
		sections.push(h('section', null,
			h('div', { class: 'toolbar' }, filter, severity,
				h('button', { type: 'button', class: 'secondary small', text: 'Expand all', onclick: () => toggleAll(true) }),
				h('button', { type: 'button', class: 'secondary small', text: 'Collapse all', onclick: () => toggleAll(false) })),
			h('div', { id: 'categories' })));
	} else {
		sections.push(h('div', { class: 'clean-banner' },
			h('strong', { text: 'No flagged API usage found.' }),
			h('p', { class: 'muted', text: 'None of the selected profiles or custom rules matched. Static analysis cannot rule out every threat: code may be downloaded or decrypted at runtime.' })));
	}
	container.replaceChildren(h('div', { class: 'report' }, sections));
	if (report.categories.length) renderCategories();
}

function toggleAll(open) {
	document.querySelectorAll('#categories details').forEach((details) => (details.open = open));
}

function apiMatches(api, query) {
	if (!query) return true;
	const haystack = [dotted(api.owner), api.name, ...api.calledVia.map(dotted),
		...api.locations.flatMap((location) => [dotted(location.className), location.method, location.path, location.targetDesc || ''])]
		.join('\n').toLowerCase();
	return haystack.includes(query);
}

function renderCategories() {
	const container = $('#categories');
	if (!container) return;
	const query = state.filter.trim().toLowerCase();
	const minimum = SEVERITIES.indexOf(state.minSeverity);
	const report = state.report;
	const categories = report.categories
		.filter((category) => SEVERITIES.indexOf(category.severity) >= minimum)
		.map((category) => ({ category, apis: category.apis.filter((api) => apiMatches(api, query)) }))
		.filter((entry) => entry.apis.length);
	if (!categories.length) {
		container.replaceChildren(h('p', { class: 'muted', text: 'No findings match the filter.' }));
		return;
	}
	const openByDefault = report.categories.length <= 3 || query;
	container.replaceChildren(...categories.map(({ category, apis }) => {
		const shownLocations = apis.reduce((total, api) => total + api.locations.length, 0);
		const details = h('details', { class: `category ${category.severity}` },
			h('summary', null,
				severityBadge(category.severity),
				h('h3', { text: category.name }),
				h('span', { class: 'count', text: `${formatNumber(category.findings)} finding${category.findings === 1 ? '' : 's'} · ${apis.length} API${apis.length === 1 ? '' : 's'}` })),
			h('div', { class: 'category-body' },
				h('p', { text: category.description }),
				apis.map((api) => renderApi(api, category, shownLocations <= 12))));
		details.open = Boolean(openByDefault || category.severity === 'critical' || category.severity === 'high');
		return details;
	}));
}

function apiLabel(api) {
	if (!api.owner) return [h('span', { class: 'method', text: `"${api.name}"` })];
	if (api.name === '*') return [h('span', { class: 'method', text: `"${dotted(api.owner)}"` })];
	const owner = dotted(api.owner);
	if (api.name === '<init>') {
		const pkg = owner.slice(0, owner.lastIndexOf('.') + 1);
		return [h('span', { class: 'owner', text: `new ${pkg}` }), h('span', { class: 'method', text: `${owner.slice(pkg.length)}()` })];
	}
	return [h('span', { class: 'owner', text: `${owner}.` }), h('span', { class: 'method', text: `${api.name}()` })];
}

function renderApi(api, category, expand) {
	const details = h('details', { class: 'api' },
		h('summary', null,
			h('span', { class: 'api-name' }, apiLabel(api)),
			h('span', { class: 'badge count', text: `×${formatNumber(api.count)}` }),
			api.kinds.filter((kind) => kind !== 'call').map((kind) => h('span', { class: 'badge', text: KIND_LABELS[kind] || kind })),
			api.calledVia.length ? h('span', { class: 'badge', title: api.calledVia.map(dotted).join('\n'), text: `via ${simpleName(api.calledVia[0])}${api.calledVia.length > 1 ? ` +${api.calledVia.length - 1}` : ''}` }) : null),
		h('ul', { class: 'locations' }, api.locations.map((location) => renderLocation(location, api.kinds.length > 1))),
		api.truncated ? h('p', { class: 'more', text: `${formatNumber(api.count - api.locations.length)} more call sites are not listed.` }) : null);
	details.open = expand || api.locations.length <= 2;
	return details;
}

function renderLocation(location, showKind) {
	const expectedPath = `${location.className}.class`;
	const showPath = location.path !== expectedPath;
	const where = h('span', { class: 'where' },
		`${dotted(location.className)}.${location.method}`,
		location.line > 0 ? h('span', { class: 'line', text: ` : line ${location.line}` }) : null,
		location.calledAs ? h('span', { class: 'line', text: ` · via ${dotted(location.calledAs)}` }) : null,
		showPath ? h('span', { class: 'path', text: location.path }) : null,
		location.kind === 'string' && location.targetDesc ? h('span', { class: 'matched', text: JSON.stringify(location.targetDesc) }) : null);
	return h('li', null, where,
		showKind && location.kind !== 'call' ? h('span', { class: 'badge', text: KIND_LABELS[location.kind] || location.kind }) : null,
		h('button', { type: 'button', class: 'secondary small', text: 'Bytecode', onclick: () => openMethod(location.path, location.method, location.methodDesc, location.insn) }));
}

function exportReport() {
	const report = state.report;
	if (!report) return;
	const blob = new Blob([JSON.stringify(report, null, 2)], { type: 'application/json' });
	const url = URL.createObjectURL(blob);
	const link = h('a', { href: url, download: `jscanner-${report.archive.name.replace(/[^\w.-]+/g, '_')}.json` });
	document.body.append(link);
	link.click();
	link.remove();
	setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function textSummary(report) {
	const lines = [
		`JScanner ${state.info?.version || ''} report for ${report.archive.name}`,
		`SHA-256: ${report.archive.sha256}`,
		`Risk: ${report.risk.level.toUpperCase()} (${report.risk.score}/100), ${report.stats.findings} findings`,
	];
	for (const category of report.categories) {
		lines.push('', `[${category.severity.toUpperCase()}] ${category.name}`);
		for (const api of category.apis) {
			const label = !api.owner ? `"${api.name}"` : api.name === '*' ? `"${dotted(api.owner)}"` : `${dotted(api.owner)}#${api.name}`;
			lines.push(`  ${label} x${api.count}`);
		}
	}
	if (report.indicators.length) {
		lines.push('', 'Indicators:');
		for (const indicator of report.indicators) lines.push(`  [${indicator.severity.toUpperCase()}] ${indicator.title}`);
	}
	return lines.join('\n');
}

// ---------------------------------------------------------------- bytecode drawer

function openDrawer(title, subtitle) {
	$('#drawer-title').textContent = title;
	$('#drawer-subtitle').textContent = subtitle || '';
	$('#drawer-body').replaceChildren(h('pre', { class: 'muted' }, h('span', { class: 'spinner' }), ' Disassembling…'));
	state.drawerText = '';
	$('#drawer').hidden = false;
	$('#drawer-close').focus();
}

function closeDrawer() {
	$('#drawer').hidden = true;
}

async function openMethod(path, method, desc, insn = -1) {
	if (!state.archive) return;
	openDrawer(`${method}`, path);
	const params = new URLSearchParams({ path, method, desc: desc || '', insn: String(insn ?? -1) });
	try {
		const listing = await api(`api/archives/${encodeURIComponent(state.archive.id)}/bytecode?${params}`);
		$('#drawer-title').textContent = listing.header;
		$('#drawer-subtitle').textContent = `${dotted(listing.className)} · ${path}`;
		let highlighted = null;
		const lines = listing.lines.map((line) => {
			const trimmed = line.text.trim();
			const isLabel = /^L\d+$/.test(trimmed);
			const text = isLabel || line.insn < 0 ? trimmed : `  ${trimmed}`;
			const classes = ['ln'];
			if (isLabel) classes.push('label');
			else if (trimmed.startsWith('LINENUMBER')) classes.push('line-number');
			else if (/^(INVOKE|LDC|NEW )/.test(trimmed)) classes.push('invoke');
			if (line.insn >= 0 && line.insn === listing.highlight) classes.push('hl');
			const element = h('div', { class: classes.join(' ') },
				h('span', { class: 'no', text: line.insn >= 0 ? line.insn : '' }),
				h('span', { class: 'code', text: text || ' ' }));
			if (classes.includes('hl')) highlighted = element;
			return element;
		});
		state.drawerText = `${listing.header}\n${listing.lines.map((line) => line.text).join('\n')}`;
		$('#drawer-body').replaceChildren(...lines);
		if (highlighted) highlighted.scrollIntoView({ block: 'center' });
	} catch (error) {
		$('#drawer-body').replaceChildren(h('pre', { text: error.message }));
	}
}

async function openClassText(path) {
	if (!state.archive) return;
	openDrawer('Full disassembly', path);
	try {
		const result = await api(`api/archives/${encodeURIComponent(state.archive.id)}/bytecode?${new URLSearchParams({ path, full: '1' })}`);
		state.drawerText = result.text;
		$('#drawer-body').replaceChildren(h('pre', { text: result.text }));
	} catch (error) {
		$('#drawer-body').replaceChildren(h('pre', { text: error.message }));
	}
}

// ---------------------------------------------------------------- class browser

function selectTab(name) {
	for (const tab of ['findings', 'classes']) {
		const active = tab === name;
		$(`#tab-${tab}`).classList.toggle('active', active);
		$(`#tab-${tab}`).setAttribute('aria-selected', String(active));
		$(`#panel-${tab}`).hidden = !active;
	}
	if (name === 'classes') loadClasses();
}

let classRequest = 0;
async function loadClasses() {
	if (!state.archive) return;
	const request = ++classRequest;
	const query = $('#class-filter').value;
	let result;
	try {
		result = await api(`api/archives/${encodeURIComponent(state.archive.id)}/classes?${new URLSearchParams({ q: query, limit: '3000' })}`);
	} catch (error) {
		toast(error.message, true);
		return;
	}
	if (request !== classRequest) return;
	$('#class-count').textContent = query
		? `${formatNumber(result.matched)} of ${formatNumber(result.total)} classes`
		: `${formatNumber(result.total)} classes`;
	const list = $('#class-list');
	list.replaceChildren(...result.classes.map((item) => h('li', {
		title: item.path,
		class: item.path === state.activeClass ? 'active' : null,
		tabindex: '0',
		onclick: (event) => showClass(item.path, event.currentTarget),
		onkeydown: (event) => {
			if (event.key === 'Enter') showClass(item.path, event.currentTarget);
		},
	}, h('span', { class: 'class-name' }, h('span', { text: dotted(item.name) }),
		item.path !== `${item.name}.class` ? h('span', { class: 'path', text: item.path }) : null),
	h('span', { class: 'muted', text: item.javaVersion }))));
	if (result.truncated) list.append(h('li', { class: 'muted', text: `${formatNumber(result.matched - result.classes.length)} more. Refine the filter to see them.` }));
}

async function showClass(path, element) {
	state.activeClass = path;
	document.querySelectorAll('#class-list li.active').forEach((item) => item.classList.remove('active'));
	element?.classList.add('active');
	const detail = $('#class-detail');
	detail.replaceChildren(h('p', { class: 'muted' }, h('span', { class: 'spinner' }), ' Loading…'));
	let view;
	try {
		view = await api(`api/archives/${encodeURIComponent(state.archive.id)}/class?${new URLSearchParams({ path })}`);
	} catch (error) {
		detail.replaceChildren(h('p', { text: error.message }));
		return;
	}
	const meta = [
		['Declared', `${view.access} · ${view.javaVersion}`],
		['Extends', view.superName ? dotted(view.superName) : '—'],
	];
	if (view.interfaces.length) meta.push(['Implements', view.interfaces.map(dotted).join(', ')]);
	if (view.sourceFile) meta.push(['Source', view.sourceFile]);
	meta.push(['Entry', view.path]);
	detail.replaceChildren(...[
		h('h3', { text: dotted(view.name) }),
		h('dl', { class: 'kv' }, meta.flatMap(([key, value]) => [h('dt', { text: key }), h('dd', { class: 'mono', text: value })])),
		h('div', { class: 'report-actions' },
			h('button', { type: 'button', class: 'secondary small', text: 'Full disassembly', onclick: () => openClassText(view.path) })),
		view.fields.length ? h('h4', { class: 'section-title', text: `Fields (${view.fields.length})` }) : null,
		view.fields.length ? h('ul', { class: 'member-list' }, view.fields.map((field) =>
			h('li', null, h('span', { class: 'meta', text: field.access ? `${field.access} ` : '' }), field.signature))) : null,
		h('h4', { class: 'section-title', text: `Methods (${view.methods.length})` }),
		h('ul', { class: 'member-list' }, view.methods.map((method) => h('li', {
			class: 'method',
			tabindex: '0',
			title: 'Show bytecode',
			onclick: () => openMethod(view.path, method.name, method.desc),
			onkeydown: (event) => {
				if (event.key === 'Enter') openMethod(view.path, method.name, method.desc);
			},
		}, method.signature, h('span', { class: 'meta', text: ` · ${method.instructions} insns${method.line > 0 ? ` · line ${method.line}` : ''}` }))))].filter(Boolean));
}

// ---------------------------------------------------------------- wiring

function wire() {
	const input = $('#file-input');
	const dropzone = $('#dropzone');
	input.addEventListener('change', () => {
		upload(input.files[0]);
		input.value = '';
	});
	dropzone.addEventListener('keydown', (event) => {
		if (event.key === 'Enter' || event.key === ' ') {
			event.preventDefault();
			input.click();
		}
	});
	let depth = 0;
	window.addEventListener('dragenter', (event) => {
		event.preventDefault();
		depth++;
		dropzone.classList.add('over');
	});
	window.addEventListener('dragleave', () => {
		if (--depth <= 0) {
			depth = 0;
			dropzone.classList.remove('over');
		}
	});
	window.addEventListener('dragover', (event) => event.preventDefault());
	window.addEventListener('drop', (event) => {
		event.preventDefault();
		depth = 0;
		dropzone.classList.remove('over');
		upload(event.dataTransfer?.files?.[0]);
	});

	$('#profiles-all').addEventListener('click', () => setAllProfiles(true));
	$('#profiles-none').addEventListener('click', () => setAllProfiles(false));
	$('#scan-button').addEventListener('click', scan);

	const search = $('#class-search');
	search.addEventListener('input', () => searchClasses(search.value));
	search.addEventListener('keydown', (event) => {
		const list = $('#class-suggestions');
		if (list.hidden || !suggestionState.items.length) return;
		if (event.key === 'ArrowDown' || event.key === 'ArrowUp') {
			event.preventDefault();
			const step = event.key === 'ArrowDown' ? 1 : -1;
			suggestionState.index = (suggestionState.index + step + suggestionState.items.length) % suggestionState.items.length;
			renderSuggestions();
		} else if (event.key === 'Enter') {
			event.preventDefault();
			chooseSuggestion(suggestionState.index);
		} else if (event.key === 'Escape') {
			list.hidden = true;
		}
	});
	search.addEventListener('blur', () => setTimeout(() => ($('#class-suggestions').hidden = true), 150));

	$('#string-form').addEventListener('submit', (event) => {
		event.preventDefault();
		const field = $('#string-input');
		const value = field.value.trim();
		if (!value) return;
		if (value.length < 3) {
			toast('String fragments need at least 3 characters', true);
			return;
		}
		if (!state.custom.strings.includes(value)) state.custom.strings.push(value);
		field.value = '';
		saveCustom();
	});

	$('#tab-findings').addEventListener('click', () => selectTab('findings'));
	$('#tab-classes').addEventListener('click', () => selectTab('classes'));
	$('#class-filter').addEventListener('input', debounce(loadClasses, 200));

	$('#drawer-close').addEventListener('click', closeDrawer);
	$('#drawer-backdrop').addEventListener('click', closeDrawer);
	$('#drawer-copy').addEventListener('click', () => copyText(state.drawerText));
	document.addEventListener('keydown', (event) => {
		if (event.key === 'Escape' && !$('#drawer').hidden) closeDrawer();
	});
}

if (!Array.isArray(state.custom.rules) || !Array.isArray(state.custom.strings)) state.custom = { rules: [], strings: [] };
wire();
renderCustom();
updateScanButton();
loadInfo();
loadProfiles().then(restoreArchive);
loadRecent();
