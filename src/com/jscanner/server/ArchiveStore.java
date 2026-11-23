package com.jscanner.server;

import java.util.ArrayList;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import com.jscanner.scan.LoadedArchive;

/**
 * Keeps recently uploaded archives in memory, evicting the least recently used ones.
 */
public final class ArchiveStore {

	private final int maxArchives;

	private final long maxBytes;

	private final LinkedHashMap<String, LoadedArchive> archives = new LinkedHashMap<>(16, 0.75f, true);

	private long bytes;

	/**
	 * Creates a new archive store.
	 *
	 * @param maxArchives The maximum number of archives
	 *
	 * @param maxBytes The maximum number of retained class bytes
	 */
	public ArchiveStore(int maxArchives, long maxBytes) {
		this.maxArchives = Math.max(1, maxArchives);
		this.maxBytes = maxBytes;
	}

	/**
	 * Stores an archive.
	 *
	 * @param archive The archive
	 */
	public synchronized void put(LoadedArchive archive) {
		archives.put(archive.id(), archive);
		bytes += archive.retainedBytes();
		Iterator<Map.Entry<String, LoadedArchive>> iterator = archives.entrySet().iterator();
		while (iterator.hasNext() && archives.size() > 1 && (archives.size() > maxArchives || bytes > maxBytes)) {
			LoadedArchive eldest = iterator.next().getValue();
			if (eldest == archive) continue;
			bytes -= eldest.retainedBytes();
			iterator.remove();
		}
	}

	/**
	 * Gets an archive.
	 *
	 * @param id The archive id
	 *
	 * @return The archive, or null if it does not exist (or was evicted)
	 */
	public synchronized LoadedArchive get(String id) {
		return archives.get(id);
	}

	/**
	 * Removes an archive.
	 *
	 * @param id The archive id
	 *
	 * @return true if the archive existed
	 */
	public synchronized boolean remove(String id) {
		LoadedArchive archive = archives.remove(id);
		if (archive == null) return false;
		bytes -= archive.retainedBytes();
		return true;
	}

	/**
	 * Lists the stored archives, most recently used first.
	 *
	 * @return The archive summaries
	 */
	public synchronized List<LoadedArchive.Summary> list() {
		List<LoadedArchive.Summary> summaries = new ArrayList<>();
		for (LoadedArchive archive : archives.values())
			summaries.add(0, archive.summary());
		return summaries;
	}

}
