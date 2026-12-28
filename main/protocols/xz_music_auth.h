#ifndef XZ_MUSIC_AUTH_H
#define XZ_MUSIC_AUTH_H

#include <cstring>

// Shared device credentials used by protocol HTTP calls and by the music
// streaming worker. Both must use the same NVS settings/default token.
std::string xz_music_auth_token();
std::string xz_music_auth_device_id();

#endif  // XZ_MUSIC_AUTH_H
