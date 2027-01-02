// audio_clip.h - decode an audio file (wav, mp3, flac) into an AudioClip
// for the audio-file response, and the native "open file" dialog.
#pragma once
#include <string>

#include "canvas_model.h"

namespace kcui {

// True for the extensions load_audio_clip reads (.wav .mp3 .flac).
bool is_audio_file(const std::string& path);
// Decodes the first kClipMaxS seconds of the file, mixed to mono, at the
// file's own sample rate. *truncated: the file was longer.
bool load_audio_clip(const std::string& path, AudioClip& out, bool* truncated, std::string& error);

// Modal "choose an audio file" dialog (Windows, macOS). owner: the
// editor's window (HWND) or null. Call outside an ImGui frame. False if
// cancelled or not available on this platform.
// (picture: for image files instead)
bool open_file_dialog(void* owner, std::string& path, bool picture);

}  // namespace kcui
