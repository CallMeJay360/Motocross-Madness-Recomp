// Skip intro: goes straight to the start screen instead of playing the logo video.
#pragma once

namespace moto {

// Any thread. Starts off.
bool SkipIntro();
void SetSkipIntro(bool skip);

}  // namespace moto
