// audio_clip_mac.mm - the macOS "open file" dialog for audio files (ARC).
#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "audio_clip.h"

namespace kcui {

bool open_file_dialog(void* owner, std::string& path, bool picture) {
    (void)owner;
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.message = picture ? @"Choose a picture to hear" : @"Choose a sound to use as the effect (wav, mp3 or flac)";
    NSMutableArray* types = [NSMutableArray array];
    if (picture) [types addObject:UTTypeImage];
    else for (NSString* ext in @[ @"wav", @"mp3", @"flac" ]) {
        UTType* t = [UTType typeWithFilenameExtension:ext];
        if (t) [types addObject:t];
    }
    if (types.count) panel.allowedContentTypes = types;
    if ([panel runModal] != NSModalResponseOK || panel.URLs.count == 0) return false;
    path = [[panel.URLs[0] path] UTF8String];
    return true;
}

}  // namespace kcui
