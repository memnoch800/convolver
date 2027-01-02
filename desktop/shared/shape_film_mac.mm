// shape_film_mac.mm - frames of a film through AVFoundation (ARC).
#import <AVFoundation/AVFoundation.h>

#include <chrono>

#include "shape.h"

namespace kcui {

bool decode_video_mac(const std::string& path, double seconds, double patience, FilmMaker& out) {
    @autoreleasepool {
        NSString* file = [NSString stringWithUTF8String:path.c_str()];
        if (!file) return false;
        AVURLAsset* asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:file] options:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        AVAssetTrack* track = [[asset tracksWithMediaType:AVMediaTypeVideo] firstObject];
#pragma clang diagnostic pop
        if (!track) return false;
        NSError* err = nil;
        AVAssetReader* reader = [AVAssetReader assetReaderWithAsset:asset error:&err];
        if (!reader) return false;
        AVAssetReaderTrackOutput* o = [AVAssetReaderTrackOutput
            assetReaderTrackOutputWithTrack:track
                             outputSettings:@{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)}];
        o.alwaysCopiesSampleData = NO;
        if (![reader canAddOutput:o]) return false;
        [reader addOutput:o];
        reader.timeRange = CMTimeRangeMake(kCMTimeZero, CMTimeMakeWithSeconds(seconds, 600));
        if (![reader startReading]) return false;
        bool any = false;
        const auto start = std::chrono::steady_clock::now();
        for (;;) {
            @autoreleasepool {
                CMSampleBufferRef s = [o copyNextSampleBuffer];
                if (!s) break;
                CVImageBufferRef px = CMSampleBufferGetImageBuffer(s);
                if (px && CVPixelBufferLockBaseAddress(px, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess) {
                    const int rgb[3] = {2, 1, 0};
                    const auto* p = (const std::uint8_t*)CVPixelBufferGetBaseAddress(px);
                    if (p) {
                        out.add(p, (int)CVPixelBufferGetWidth(px), (int)CVPixelBufferGetHeight(px), 4,
                                (std::ptrdiff_t)CVPixelBufferGetBytesPerRow(px), rgb);
                        any = true;
                    }
                    CVPixelBufferUnlockBaseAddress(px, kCVPixelBufferLock_ReadOnly);
                }
                CFRelease(s);
            }
            if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() > patience) break;
        }
        [reader cancelReading];
        return any;
    }
}

}  // namespace kcui
