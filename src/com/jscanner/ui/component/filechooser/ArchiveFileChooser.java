package com.jscanner.ui.component.filechooser;

import java.awt.Component;
import java.io.File;
import java.io.IOException;

import javax.swing.JOptionPane;
import javax.swing.filechooser.FileFilter;
import javax.swing.filechooser.FileNameExtensionFilter;

import com.jscanner.scan.ArchiveLoader;
import com.jscanner.scan.LoadedArchive;
import com.jscanner.ui.component.ComponentFileChooser;

/**
 * The "Archives" file chooser.
 * 
 * @author Desmond Jackson
 */
public class ArchiveFileChooser extends ComponentFileChooser {

	/**
	 * The serial uid.
	 */
	private static final long serialVersionUID = -2846583962767273693L;
	
	/**
	 * The component that invoked the file chooser.
	 */
	private Component invoker;
	
	/**
	 * Creates a new "Archives" file chooser.
	 * 
	 * @param invoker The component that invoked the file chooser
	 */
	public ArchiveFileChooser(Component invoker) {
		this.invoker = invoker;
	}
	
	/**
	 * Gets the selected archive.
	 * 
	 * @return The selected archive, or null if nothing was selected or the file could not be read
	 */
	public LoadedArchive getSelectedArchive() {
		if (showOpenDialog(invoker) == APPROVE_OPTION) {
			File selectedFile = getSelectedFile();
			try {
				return ArchiveLoader.load(selectedFile.toPath());
			} catch (IOException | RuntimeException e) {
				JOptionPane.showMessageDialog(invoker, "Could not read " + selectedFile.getName() + ":\n" + e.getMessage(),
						"JScanner", JOptionPane.ERROR_MESSAGE);
			}
		}
		return null;
	}

	@Override
	public FileFilter getCustomFileFilter() {
		return new FileNameExtensionFilter("Archives", new String[] {"class", "jar", "war", "ear", "zip"});
	}

}
