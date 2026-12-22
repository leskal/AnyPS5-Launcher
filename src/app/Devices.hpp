#pragma once

// The PC's graphics cards and microphones, named as AnyPS5 sees them.

#include <string>
#include <vector>

namespace app {

// The names of the graphics cards Vulkan offers, which ANYPS5_GPU is compared with.
// Loads the cards' drivers, so it can take a moment: not for the drawing thread.
std::vector<std::string> GraphicsCards();

// The names of SDL's recording devices, which ANYPS5_AUDIO_IN_DEVICE takes. Two of the
// same name are left out: AnyPS5 refuses a name it finds twice. For the main thread.
std::vector<std::string> Microphones();

}  // namespace app
