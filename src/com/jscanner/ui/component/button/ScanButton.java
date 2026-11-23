package com.jscanner.ui.component.button;

import java.awt.event.ActionEvent;
import java.util.List;
import java.util.Map;

import com.jscanner.scan.ThreatProfile;
import com.jscanner.scan.ThreatProfiles;
import com.jscanner.scan.ThreatScanner;
import com.jscanner.ui.component.ComponentButton;
import com.jscanner.ui.impl.JScannerUI;
import com.jscanner.ui.impl.SelectThreatsUI;

/**
 * The "Scan" button.
 * 
 * @author Desmond Jackson
 */
public class ScanButton extends ComponentButton {

	/**
	 * The serial uid.
	 */
	private static final long serialVersionUID = 2616320470283675465L;

	/**
	 * Creates a new "Scan" button.
	 */
	public ScanButton() {
		super("Scan");
	}

	@Override
	public void actionPerformed(ActionEvent e) {
		SelectThreatsUI threatsUI = SelectThreatsUI.getInstance(this);
		JScannerUI jscannerUI = threatsUI.getParent();
		Map<String, List<String>> threats = threatsUI.getThreatTree().getSelectThreats();
		List<ThreatProfile> profiles = threats.isEmpty() ? ThreatProfiles.all() : List.of(ThreatProfile.custom(threats));
		jscannerUI.getLogger().log(ThreatScanner.scan(threatsUI.getArchive(), profiles).toText());
		threatsUI.dispose();
		jscannerUI.setVisible(true);
	}

}
