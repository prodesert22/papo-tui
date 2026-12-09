/* The computer's sound on macOS, for sharing it with the screen. ScreenCaptureKit gives the whole
 * output without this process's own sound (excludesCurrentProcessAudio): the call and the
 * notification sounds play here, so the people in the call never hear themselves come back. It
 * is one stream, serial 1, which is there for as long as the system can capture; the
 * permission is the Screen Recording one that sharing the screen already asks for. */
#include "platform/system_audio.h"
#import <CoreMedia/CoreMedia.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <stdlib.h>
#include <string.h>

#define WHOLE_OUTPUT 1u

/* Receives the samples on its own queue and hands them to the sink until stopped. */
@interface PapoSystemAudio : NSObject <SCStreamOutput, SCStreamDelegate>
@property(nonatomic) system_audio_sink sink;
@property(nonatomic) void *context;
@property(nonatomic) BOOL stopped;
@property(nonatomic, strong) SCStream *stream;
@end

@implementation PapoSystemAudio

- (void)failed
{
    @synchronized(self) {
        if (!self.stopped) {
            self.stopped = YES;
            self.sink(self.context, NULL, 0);
        }
    }
}

- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error
{
    (void)stream;
    (void)error;
    [self failed];
}

/* Planar or interleaved floats, one or two channels, become interleaved stereo. */
- (void)stream:(SCStream *)stream
    didOutputSampleBuffer:(CMSampleBufferRef)buffer
                   ofType:(SCStreamOutputType)type
{
    (void)stream;
    if (type != SCStreamOutputTypeAudio || !CMSampleBufferIsValid(buffer))
        return;
    CMItemCount frames = CMSampleBufferGetNumSamples(buffer);
    size_t size = 0;
    if (frames <= 0 || frames > 48000 ||
        CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(buffer, &size, NULL, 0, NULL, NULL,
                                                                0, NULL) != noErr ||
        size < sizeof(AudioBufferList))
        return;
    AudioBufferList *list = malloc(size);
    float *interleaved = malloc((size_t)frames * 2 * sizeof(float));
    CMBlockBufferRef block = NULL;
    if (list && interleaved &&
        CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            buffer, NULL, list, size, NULL, NULL,
            kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &block) == noErr &&
        list->mNumberBuffers >= 1) {
        size_t count = (size_t)frames;
        const AudioBuffer *first = &list->mBuffers[0];
        const AudioBuffer *second = list->mNumberBuffers >= 2 ? &list->mBuffers[1] : first;
        bool planar = list->mNumberBuffers >= 2 && first->mNumberChannels == 1;
        bool together = list->mNumberBuffers == 1 && first->mNumberChannels == 2;
        size_t need = count * sizeof(float) * (together ? 2 : 1);
        if (first->mData && second->mData && first->mDataByteSize >= need &&
            second->mDataByteSize >= (planar ? need : 0)) {
            const float *left = first->mData, *right = second->mData;
            for (size_t i = 0; i < count; ++i) {
                interleaved[2 * i] = together ? left[2 * i] : left[i];
                interleaved[2 * i + 1] = together ? left[2 * i + 1] : planar ? right[i] : left[i];
            }
            @synchronized(self) {
                if (!self.stopped)
                    self.sink(self.context, interleaved, count);
            }
        }
    }
    if (block)
        CFRelease(block);
    free(interleaved);
    free(list);
}

@end

struct system_audio {
    void *capture; /* PapoSystemAudio, retained while it runs. */
    void *queue;   /* dispatch_queue_t, retained: where the samples arrive. */
};

system_audio *system_audio_open(void)
{
    if (@available(macOS 13.0, *)) {
        system_audio *audio = calloc(1, sizeof(*audio));
        if (audio)
            audio->queue = (__bridge_retained void *)dispatch_queue_create("papo.system-audio",
                                                                           DISPATCH_QUEUE_SERIAL);
        return audio;
    }
    return NULL;
}

size_t system_audio_streams(system_audio *audio, uint32_t *serials, size_t limit)
{
    if (!audio || !limit)
        return 0;
    serials[0] = WHOLE_OUTPUT;
    return 1;
}

bool system_audio_capture(system_audio *audio, uint32_t serial, system_audio_sink sink,
                          void *context)
{
    if (!audio || serial != WHOLE_OUTPUT || !sink || audio->capture)
        return false;
    if (@available(macOS 13.0, *)) {
        PapoSystemAudio *capture = [[PapoSystemAudio alloc] init];
        capture.sink = sink;
        capture.context = context;
        audio->capture = (__bridge_retained void *)capture;
        dispatch_queue_t queue = (__bridge dispatch_queue_t)audio->queue;
        [SCShareableContent
            getShareableContentExcludingDesktopWindows:YES
                                   onScreenWindowsOnly:YES
                                     completionHandler:^(SCShareableContent *content,
                                                         NSError *error) {
                                       (void)error;
                                       @synchronized(capture) {
                                           if (capture.stopped)
                                               return;
                                       }
                                       if (!content || content.displays.count == 0) {
                                           /* No permission, or no display to attach it to. */
                                           [capture failed];
                                           return;
                                       }
                                       SCContentFilter *filter = [[SCContentFilter alloc]
                                            initWithDisplay:content.displays[0]
                                           excludingWindows:@[]];
                                       SCStreamConfiguration *configuration =
                                           [[SCStreamConfiguration alloc] init];
                                       configuration.capturesAudio = YES;
                                       configuration.excludesCurrentProcessAudio = YES;
                                       configuration.sampleRate = 48000;
                                       configuration.channelCount = 2;
                                       /* The picture is not used: the smallest, the slowest. */
                                       configuration.width = 2;
                                       configuration.height = 2;
                                       configuration.minimumFrameInterval = CMTimeMake(1, 1);
                                       SCStream *stream =
                                           [[SCStream alloc] initWithFilter:filter
                                                              configuration:configuration
                                                                   delegate:capture];
                                       NSError *added = nil;
                                       if (![stream addStreamOutput:capture
                                                               type:SCStreamOutputTypeAudio
                                                 sampleHandlerQueue:queue
                                                              error:&added]) {
                                           [capture failed];
                                           return;
                                       }
                                       @synchronized(capture) {
                                           if (capture.stopped)
                                               return;
                                           capture.stream = stream;
                                       }
                                       [stream
                                           startCaptureWithCompletionHandler:^(NSError *started) {
                                             if (started)
                                                 [capture failed];
                                           }];
                                     }];
        return true;
    }
    return false;
}

void system_audio_capture_stop(system_audio *audio, uint32_t serial)
{
    if (!audio || serial != WHOLE_OUTPUT || !audio->capture)
        return;
    PapoSystemAudio *capture = (__bridge_transfer PapoSystemAudio *)audio->capture;
    audio->capture = NULL;
    SCStream *stream = nil;
    @synchronized(capture) {
        capture.stopped = YES;
        stream = capture.stream;
        capture.stream = nil;
    }
    [stream stopCaptureWithCompletionHandler:nil];
}

void system_audio_close(system_audio *audio)
{
    if (!audio)
        return;
    system_audio_capture_stop(audio, WHOLE_OUTPUT);
    if (audio->queue)
        (void)(__bridge_transfer dispatch_queue_t)audio->queue;
    free(audio);
}
