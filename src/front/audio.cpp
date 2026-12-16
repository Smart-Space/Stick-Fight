#include <raylib.h>

#include "front/audio.h"

namespace sf::front::audio {

void Init() {
    InitAudioDevice();
    // TODO(D13): generate SFX at runtime (jsfxr-style) instead of loading assets.
}

void Shutdown() {
    if (IsAudioDeviceReady()) {
        CloseAudioDevice();
    }
}

} // namespace sf::front::audio
