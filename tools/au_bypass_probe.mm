// Drives the bypass switch of a built AU the way a host does and checks that
// the web UI and the parameter never disagree.
//
// Written for the bug found in FL Studio on 02.01.2027: after a bypass the
// switch in the plugin did nothing any more. The switch sends the opposite of
// what the UI believes, so a UI that missed an update sends the value the
// parameter already has, JUCE drops it as unchanged, and no update ever comes
// back. This probe looks for every way the UI can miss one.
//
// Loads the component straight from the given path and registers it only inside
// this process, so nothing has to be installed and the system's AU registry is
// not touched. Audio runs on a second thread the whole time.
//
// Usage: TagoPitchAuBypassProbe <path/to/TagoPitch.component> [rounds] [name filter]
// Prints one line per scenario, exit code 1 if any round went out of sync.

#import <AudioToolbox/AudioToolbox.h>
#import <AudioUnit/AUCocoaUIView.h>
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <atomic>
#include <cmath>
#include <dlfcn.h>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// Private WebKit switch, test only. The probe window stays behind all other
// windows, and WebKit would pause a page it considers covered.
@interface WKWebView (ProbePrivate)
- (void) _setWindowOcclusionDetectionEnabled: (BOOL) enabled;
@end

namespace
{
constexpr double sampleRate = 44100.0;
constexpr UInt32 blockSize = 512;

// How long the host keeps the main thread busy between two event loop passes.
// A DAW draws its own windows there, and every update for the web UI has to
// wait for that. 0 = idle host.
double busyMs = 0.0;

void pump (double seconds)
{
    NSDate* end = [NSDate dateWithTimeIntervalSinceNow: seconds];
    for (;;)
    {
        @autoreleasepool
        {
            NSEvent* e = [NSApp nextEventMatchingMask: NSEventMaskAny
                                            untilDate: [NSDate dateWithTimeIntervalSinceNow: 0.002]
                                               inMode: NSDefaultRunLoopMode
                                              dequeue: YES];
            if (e != nil)
                [NSApp sendEvent: e];
        }
        if (busyMs > 0.0)
            std::this_thread::sleep_for (std::chrono::microseconds ((int) (busyMs * 1000.0)));
        if ([end timeIntervalSinceNow] <= 0)
            return;
    }
}

bool waitFor (double seconds, const std::function<bool()>& done)
{
    NSDate* end = [NSDate dateWithTimeIntervalSinceNow: seconds];
    while (! done())
    {
        if ([end timeIntervalSinceNow] <= 0)
            return false;
        pump (0.005);
    }
    return true;
}

OSStatus inputCallback (void* ref, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32,
                        UInt32 n, AudioBufferList* io)
{
    auto& phase = *static_cast<double*> (ref);
    for (UInt32 i = 0; i < n; ++i)
    {
        const auto x = (float) (0.2 * std::sin (phase));
        phase += 2.0 * M_PI * 220.0 / sampleRate;
        for (UInt32 b = 0; b < io->mNumberBuffers; ++b)
            static_cast<float*> (io->mBuffers[b].mData)[i] = x;
    }
    return noErr;
}

class Host
{
public:
    explicit Host (const std::string& bundlePath)
    {
        NSBundle* bundle = [NSBundle bundleWithPath: @(bundlePath.c_str())];
        NSDictionary* info = [[bundle objectForInfoDictionaryKey: @"AudioComponents"] firstObject];
        void* lib = dlopen (bundle.executablePath.UTF8String, RTLD_NOW | RTLD_LOCAL);
        if (lib == nullptr || info == nil)
            fail ("cannot load the component");

        auto factory = (AudioComponentFactoryFunction) dlsym (lib, [info[@"factoryFunction"] UTF8String]);
        if (factory == nullptr)
            fail ("no factory function");

        const AudioComponentDescription desc { kAudioUnitType_Effect, 'TgPt', 'Tago', 0, 0 };
        const auto component = AudioComponentRegister (&desc, CFSTR ("TagoBeats: TagoPitch (probe)"),
                                                       0x7fffffff, factory);
        check (AudioComponentInstanceNew (component, &au), "instance");

        AudioStreamBasicDescription fmt {};
        fmt.mSampleRate = sampleRate;
        fmt.mFormatID = kAudioFormatLinearPCM;
        fmt.mFormatFlags = (AudioFormatFlags) kAudioFormatFlagsNativeFloatPacked | (AudioFormatFlags) kAudioFormatFlagIsNonInterleaved;
        fmt.mBytesPerPacket = fmt.mBytesPerFrame = 4;
        fmt.mFramesPerPacket = 1;
        fmt.mChannelsPerFrame = 2;
        fmt.mBitsPerChannel = 32;
        check (AudioUnitSetProperty (au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof (fmt)), "input format");
        check (AudioUnitSetProperty (au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &fmt, sizeof (fmt)), "output format");

        const AURenderCallbackStruct cb { inputCallback, &phase };
        check (AudioUnitSetProperty (au, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof (cb)), "callback");
        UInt32 maxFrames = blockSize;
        check (AudioUnitSetProperty (au, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, sizeof (maxFrames)), "max frames");
        check (AudioUnitInitialize (au), "initialize");

        findBypassParameter();

        audio = std::thread ([this] { render(); });

        window = [[NSWindow alloc] initWithContentRect: NSMakeRect (40, 40, 560, 360)
                                             styleMask: NSWindowStyleMaskTitled
                                               backing: NSBackingStoreBuffered
                                                 defer: NO];
        window.releasedWhenClosed = NO;
        window.title = @"TagoPitch bypass probe";
    }

    ~Host()
    {
        closeEditor();
        running = false;
        audio.join();
        AudioUnitUninitialize (au);
        AudioComponentInstanceDispose (au);
    }

    void openEditor()
    {
        UInt32 size = 0;
        check (AudioUnitGetPropertyInfo (au, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, &size, nullptr), "ui info");
        std::vector<char> data (size);
        check (AudioUnitGetProperty (au, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, data.data(), &size), "ui");
        auto* ui = reinterpret_cast<AudioUnitCocoaViewInfo*> (data.data());

        NSBundle* bundle = [NSBundle bundleWithURL: (__bridge NSURL*) ui->mCocoaAUViewBundleLocation];
        Class cls = [bundle classNamed: (__bridge NSString*) ui->mCocoaAUViewClass[0]];
        if (cls == nil)
            cls = NSClassFromString ((__bridge NSString*) ui->mCocoaAUViewClass[0]);

        @autoreleasepool
        {
            id<AUCocoaUIBase> viewFactory = [[cls alloc] init];
            view = [viewFactory uiViewForAudioUnit: au withSize: NSMakeSize (560, 360)];
            [window.contentView addSubview: view];
        }
        web = findWebView (view);
        if (web == nil)
            fail ("no web view in the editor");
        if ([web respondsToSelector: @selector (_setWindowOcclusionDetectionEnabled:)])
            [web _setWindowOcclusionDetectionEnabled: NO];
        showWindow();
        waitForPage();
    }

    void closeEditor()
    {
        if (view == nil)
            return;
        @autoreleasepool
        {
            [view removeFromSuperview];
            view = nil;
            web = nil;
        }
        [window orderOut: nil];
        pump (0.05);
    }

    // Keeps the editor alive and only hides it, as FL does on TAB.
    void hideView() { [view setHidden: YES]; }
    void unhideView() { [view setHidden: NO]; }
    void hideWindow() { [window orderOut: nil]; }
    void showWindow() { [window orderBack: nil]; }

    void waitForPage()
    {
        if (! waitFor (5.0, [this] { return eval (@"document.getElementById('power') ? 1 : 0") == 1; }))
            fail ("the page did not come up");
        pump (0.15); // give late updates every chance to arrive
    }

    bool uiBypassed() { return eval (@"document.getElementById('plugin').classList.contains('bypassed') ? 1 : 0") == 1; }

    // True once per page load. Hiding a window can reload the page too.
    bool pageIsNew() { return eval (@"(seen => (window.probeSeen = true, seen ? 0 : 1))(window.probeSeen)") == 1; }

    bool paramBypassed()
    {
        AudioUnitParameterValue v = 0;
        check (AudioUnitGetParameter (au, bypassId, kAudioUnitScope_Global, 0, &v), "get bypass");
        return v >= 0.5f;
    }

    void click (double settle = 0.08)
    {
        eval (@"(document.getElementById('power').dispatchEvent(new MouseEvent('click', {bubbles: true})), 1)");
        pump (settle);
    }

    // A real click through the window, including the keyboard focus hand-over.
    void nativeClick()
    {
        const double x = eval (@"(r => r.left + r.width / 2)(document.getElementById('power').getBoundingClientRect())");
        const double y = eval (@"(r => r.top + r.height / 2)(document.getElementById('power').getBoundingClientRect())");
        const NSPoint p = [web convertPoint: NSMakePoint (x, web.isFlipped ? y : web.bounds.size.height - y) toView: nil];
        for (const auto type : { NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp })
        {
            [window sendEvent: [NSEvent mouseEventWithType: type
                                                  location: p
                                             modifierFlags: 0
                                                 timestamp: NSProcessInfo.processInfo.systemUptime
                                              windowNumber: window.windowNumber
                                                   context: nil
                                               eventNumber: 0
                                                clickCount: 1
                                                  pressure: 1]];
            pump (0.03);
        }
        pump (0.15);
    }

    void setBypassProperty (bool on)
    {
        UInt32 v = on ? 1 : 0;
        check (AudioUnitSetProperty (au, kAudioUnitProperty_BypassEffect, kAudioUnitScope_Global, 0, &v, sizeof (v)), "set bypass property");
    }

    void setBypassParameter (bool on)
    {
        check (AudioUnitSetParameter (au, bypassId, kAudioUnitScope_Global, 0, on ? 1.0f : 0.0f, 0), "set bypass parameter");
    }

    void setBypassFromAudioThread (bool on)
    {
        std::thread ([this, on] { setBypassParameter (on); }).join();
    }

    // Automation writing the parameter from the audio side during the action.
    void hammerWhile (const std::function<void()>& action)
    {
        std::atomic<bool> stop { false };
        std::thread writer ([&] {
            for (bool on = false; ! stop; on = ! on)
            {
                setBypassParameter (on);
                std::this_thread::sleep_for (std::chrono::microseconds (700));
            }
        });
        action();
        stop = true;
        // Keep the event loop alive, the writer may be waiting for it.
        std::thread joiner ([&] { writer.join(); });
        pump (0.02);
        joiner.join();
    }

    void saveAndRestoreState (bool bypassOn)
    {
        setBypassParameter (bypassOn);
        CFPropertyListRef state = nullptr;
        UInt32 size = sizeof (state);
        check (AudioUnitGetProperty (au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, &size), "save state");
        setBypassParameter (! bypassOn);
        pump (0.05);
        check (AudioUnitSetProperty (au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, sizeof (state)), "restore state");
        CFRelease (state);
    }

private:
    [[noreturn]] static void fail (const char* what)
    {
        fprintf (stderr, "probe cannot run: %s\n", what);
        exit (2);
    }

    static void check (OSStatus s, const char* what)
    {
        if (s != noErr)
        {
            fprintf (stderr, "probe cannot run: %s failed with %d\n", what, (int) s);
            exit (2);
        }
    }

    static WKWebView* findWebView (NSView* v)
    {
        if ([v isKindOfClass: [WKWebView class]])
            return (WKWebView*) v;
        for (NSView* sub in v.subviews)
            if (WKWebView* found = findWebView (sub))
                return found;
        return nil;
    }

    double eval (NSString* js)
    {
        struct Reply { bool done = false; double value = -1.0; };
        auto reply = std::make_shared<Reply>();
        [web evaluateJavaScript: js
              completionHandler: ^(id value, NSError*) {
                  if ([value isKindOfClass: [NSNumber class]])
                      reply->value = [value doubleValue];
                  reply->done = true;
              }];
        waitFor (5.0, [&] { return reply->done; });
        return reply->value;
    }

    void findBypassParameter()
    {
        UInt32 size = 0;
        check (AudioUnitGetPropertyInfo (au, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, &size, nullptr), "parameter list");
        std::vector<AudioUnitParameterID> ids (size / sizeof (AudioUnitParameterID));
        check (AudioUnitGetProperty (au, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, ids.data(), &size), "parameter list");
        for (const auto id : ids)
        {
            AudioUnitParameterInfo info {};
            UInt32 infoSize = sizeof (info);
            check (AudioUnitGetProperty (au, kAudioUnitProperty_ParameterInfo, kAudioUnitScope_Global, id, &info, &infoSize), "parameter info");
            if (std::string (info.name) == "Bypass")
            {
                bypassId = id;
                return;
            }
        }
        fail ("no bypass parameter");
    }

    void render()
    {
        std::vector<float> left (blockSize), right (blockSize);
        struct { AudioBufferList list; AudioBuffer second; } buffers;
        AudioTimeStamp ts {};
        ts.mFlags = kAudioTimeStampSampleTimeValid;
        while (running)
        {
            buffers.list.mNumberBuffers = 2;
            buffers.list.mBuffers[0] = { 1, blockSize * 4, left.data() };
            buffers.list.mBuffers[1] = { 1, blockSize * 4, right.data() };
            AudioUnitRenderActionFlags flags = 0;
            AudioUnitRender (au, &flags, &ts, 0, blockSize, &buffers.list);
            ts.mSampleTime += blockSize;
            std::this_thread::sleep_for (std::chrono::microseconds (11000));
        }
    }

    AudioUnit au = nullptr;
    AudioUnitParameterID bypassId = 0;
    double phase = 0.0;
    std::atomic<bool> running { true };
    std::thread audio;
    NSWindow* window = nil;
    NSView* view = nil;
    WKWebView* web = nil;
};

struct Result
{
    int rounds = 0, stale = 0, dead = 0, reloads = 0;
};

// In sync = the UI shows what the parameter says. Alive = a click flips it.
void judge (Host& h, Result& r, const std::function<void (Host&)>& click)
{
    ++r.rounds;
    r.reloads += h.pageIsNew() ? 1 : 0;
    const bool before = h.paramBypassed();
    if (h.uiBypassed() != before)
        ++r.stale;
    click (h);
    // A busy or sleeping machine may be slow, a dead switch never answers.
    if (! waitFor (3.0, [&] { return h.paramBypassed() != before && h.uiBypassed() == h.paramBypassed(); }))
        ++r.dead;
}
} // namespace

int main (int argc, char** argv)
{
    if (argc < 2)
    {
        fprintf (stderr, "usage: %s <path/to/TagoPitch.component> [rounds]\n", argv[0]);
        return 2;
    }
    const int rounds = argc > 2 ? atoi (argv[2]) : 20;
    const std::string filter = argc > 3 ? argv[3] : "";

    int failures = 0;
    @autoreleasepool
    {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy: NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];

        Host h (argv[1]);
        const auto jsClick = [] (Host& x) { x.click(); };
        const auto nativeClick = [] (Host& x) { x.nativeClick(); };

        const auto run = [&] (const char* name, const std::function<void (int)>& step,
                              const std::function<void (Host&)>& click)
        {
            if (std::string (name).find (filter) == std::string::npos)
                return;
            // A dead switch stays dead until the page loads again, so every
            // scenario starts with a fresh window and the bypass off.
            h.setBypassParameter (false);
            h.closeEditor();
            h.openEditor();
            Result r;
            for (int i = 0; i < rounds; ++i)
            {
                step (i);
                judge (h, r, click);
            }
            const bool ok = r.stale == 0 && r.dead == 0;
            failures += ok ? 0 : 1;
            printf ("%s  %-54s rounds %3d, page loads %3d, UI wrong %3d, switch dead %3d\n",
                    ok ? "PASS" : "FAIL", name, r.rounds, r.reloads, r.stale, r.dead);
            fflush (stdout);
        };

        run ("click again and again", [] (int) {}, jsClick);
        run ("click again and again, real mouse events", [] (int) {}, nativeClick);

        run ("host sets the bypass property", [&] (int i) { h.setBypassProperty (i % 2 == 0); pump (0.08); }, jsClick);
        run ("host sets the bypass parameter", [&] (int i) { h.setBypassParameter (i % 2 == 0); pump (0.08); }, jsClick);
        run ("host sets it from another thread", [&] (int i) { h.setBypassFromAudioThread (i % 2 == 0); pump (0.08); }, jsClick);
        run ("host restores a saved state", [&] (int i) { h.saveAndRestoreState (i % 2 == 0); pump (0.08); }, jsClick);

        run ("window closed and opened, bypass off", [&] (int) { h.setBypassParameter (false); h.closeEditor(); h.openEditor(); }, jsClick);
        run ("window closed and opened, bypass on", [&] (int) { h.setBypassParameter (true); h.closeEditor(); h.openEditor(); }, jsClick);
        run ("host sets bypass while closed", [&] (int i) { h.closeEditor(); h.setBypassProperty (i % 2 == 0); h.openEditor(); }, jsClick);

        for (const double ms : { 2.0, 5.0, 10.0, 20.0, 35.0 })
        {
            const auto busy = [ms] (const char* what) { return "busy host " + std::to_string ((int) ms) + " ms, " + what; };

            run (busy ("closed and opened, bypass on").c_str(),
                 [&] (int) { h.setBypassParameter (true); h.closeEditor();
                             busyMs = ms; h.openEditor(); busyMs = 0.0; }, jsClick);
            run (busy ("view hidden and shown, bypass on").c_str(),
                 [&] (int) { h.setBypassParameter (true); pump (0.05); h.hideView(); pump (0.1);
                             busyMs = ms; h.unhideView(); pump (0.1); h.waitForPage(); busyMs = 0.0; }, jsClick);
            run (busy ("window stays open").c_str(),
                 [&] (int) { busyMs = ms; },
                 [&] (Host& x) { x.click(); pump (0.1); busyMs = 0.0; });
        }

        run ("another thread writes while the user clicks",
             [&] (int) { h.hammerWhile ([&] { for (int k = 0; k < 20; ++k) h.click (0.005); });
                         // Hundreds of updates are still queued. Only what is
                         // wrong after they are through counts.
                         pump (0.3); waitFor (3.0, [&] { return h.uiBypassed() == h.paramBypassed(); }); }, jsClick);

        run ("view hidden and shown, bypass on",
             [&] (int) { h.setBypassParameter (true); pump (0.05); h.hideView(); pump (0.15); h.unhideView(); h.waitForPage(); }, jsClick);
        run ("view hidden and shown fast, bypass on",
             [&] (int) { h.setBypassParameter (true); pump (0.05); h.hideView(); h.unhideView(); pump (0.2); h.waitForPage(); }, jsClick);
        run ("host flips bypass while the view is hidden",
             [&] (int i) { h.setBypassParameter (i % 2 != 0); pump (0.05); h.hideView(); pump (0.15);
                           h.setBypassProperty (i % 2 == 0); pump (0.05); h.unhideView(); h.waitForPage(); }, jsClick);
        run ("host flips bypass while the window is hidden",
             [&] (int i) { h.setBypassParameter (i % 2 != 0); pump (0.05); h.hideWindow(); pump (0.15);
                           h.setBypassProperty (i % 2 == 0); pump (0.05); h.showWindow(); pump (0.1); h.waitForPage(); }, jsClick);
    }
    printf ("%s\n", failures == 0 ? "ALL PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
