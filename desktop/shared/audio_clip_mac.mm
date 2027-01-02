// audio_clip_mac.mm - the macOS "open file" dialog for audio files (ARC).
#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "audio_clip.h"

namespace kcui {

bool open_file_dialog(void* owner, std::string& path, int kind) {
    (void)owner;
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.message = kind == 3 ? @"Choose a 3D file (stl) to hear" : kind == 4 ? @"Choose a film (gif, mp4, mov) to hear" : kind == 2 ? @"Choose a picture to hear" : @"Choose a sound to use as the effect (wav, mp3 or flac)";
    NSMutableArray* types = [NSMutableArray array];
    if (kind == 2) [types addObject:UTTypeImage];
    else for (NSString* ext in (kind == 3 ? @[ @"stl" ] : kind == 4 ? @[ @"gif", @"mp4", @"mov", @"m4v" ] : @[ @"wav", @"mp3", @"flac" ])) {
        UTType* t = [UTType typeWithFilenameExtension:ext];
        if (t) [types addObject:t];
    }
    if (types.count) panel.allowedContentTypes = types;
    if ([panel runModal] != NSModalResponseOK || panel.URLs.count == 0) return false;
    path = [[panel.URLs[0] path] UTF8String];
    return true;
}

}  // namespace kcui
