// GENERIC (Windows). The host's trainer menu page: larp (1.3.0 and later) and LarpCity Neo map a page shared with
// a mod menu inside the title when LARP_TRAINER=1 (the Z-ROX protocol, from Darner / Zettrox's
// cgbj-controller-hold.patch, GPL-3.0). The host publishes the pads' buttons there; while the menu says it is open
// and keeps its heartbeat going, the host holds the buttons that drive a menu (D-pad, A, B, LB, RB) back from the
// title, so D-pad down moves the menu and does not open the phone. A heartbeat that stops ends the hold within a
// second.
//
// Page at 0x5A524F580000 ("ZROX"): u32 magic 0x5A524F58, version, buttons, menu_open, heartbeat.
//
// Chiev turns the host's switch on itself (Arm, from DllMain: the mods load before the host's input starts) unless
// the user set LARP_TRAINER or DARNER_TRAINER, so nobody has to set it by hand. A host without the page (an older
// larp, vodka) is left as it is: nothing is written.
#pragma once

namespace shvi::hostshare {

// LARP_TRAINER=1 for the host, unless LARP_TRAINER or DARNER_TRAINER is already set. DllMain-safe.
void Arm();

// Once per game tick: whether a plugin's menu is open now. Writes menu_open and the heartbeat when the host has
// mapped the page; looks for it again every few seconds until it has.
void Update(bool menuOpen);

}  // namespace shvi::hostshare
