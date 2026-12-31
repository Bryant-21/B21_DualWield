#pragma once

namespace dw::leftclip {
// Game data ready. The left gun's magazine beside the right one's on the game's own HUD.
void Install();
// The left gun's rounds, or -1 with no left gun out. Any thread.
void Set(int rounds, bool rightHandGun);
}
