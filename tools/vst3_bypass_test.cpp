// Bypass of a built VST3, loaded and switched like a host does. bypass_test.cpp
// checks the processor itself, this one covers the VST3 wrapper around it: the
// reported latency, the bypass parameter and the audio that really comes out.
//
// Loads the bundle from the given path, nothing has to be installed.
//
// Usage: TagoPitchVst3BypassTest <path/to/TagoPitch.vst3>

#include <cmath>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

namespace
{
using Signal = std::vector<std::vector<float>>; // [channel][sample]

Signal makeInput (int channels, int samples)
{
    std::mt19937 rng (20270102);
    std::uniform_real_distribution<float> noise (-0.3f, 0.3f);
    Signal x ((size_t) channels, std::vector<float> ((size_t) samples));
    for (auto& c : x)
        for (auto& v : c)
            v = noise (rng);
    return x;
}

void setByName (juce::AudioPluginInstance& p, const juce::String& name, float normalised)
{
    for (auto* param : p.getParameters())
        if (param->getName (100) == name)
            return param->setValue (normalised);
    std::cerr << "no parameter " << name << "\n";
    std::exit (2);
}

struct Render
{
    Signal out;
    int latency = 0;
};

// Bypass on at onAt and off at offAt, -1 = never.
Render render (juce::AudioPluginFormatManager& formats, const juce::PluginDescription& type,
               const Signal& in, double sampleRate, int block, int onAt, int offAt)
{
    juce::String error;
    auto p = formats.createPluginInstance (type, sampleRate, block, error);
    if (p == nullptr)
    {
        std::cerr << "cannot load the plugin: " << error << "\n";
        std::exit (2);
    }

    const int channels = (int) in.size();
    const auto set = channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add (set);
    layout.outputBuses.add (set);
    if (! p->setBusesLayout (layout) || p->getBypassParameter() == nullptr)
    {
        std::cerr << "layout or bypass parameter missing\n";
        std::exit (2);
    }

    setByName (*p, "Pitch", 7.0f / 24.0f); // -5 st
    setByName (*p, "Gain", 2.0f / 3.0f);   // +6 dB
    p->prepareToPlay (sampleRate, block);

    Render r;
    r.latency = p->getLatencySamples();
    r.out = in;
    juce::MidiBuffer midi;
    const int total = (int) in[0].size();
    for (int pos = 0; pos + block <= total; pos += block)
    {
        if (pos == onAt)
            p->getBypassParameter()->setValue (1.0f);
        if (pos == offAt)
            p->getBypassParameter()->setValue (0.0f);

        float* ptrs[2] = { r.out[0].data() + pos, channels > 1 ? r.out[1].data() + pos : nullptr };
        juce::AudioBuffer<float> buffer (ptrs, channels, block);
        p->processBlock (buffer, midi);
    }
    p->releaseResources();
    return r;
}

// True if out is the input late by exactly `delay` samples in [from, to).
bool isDelayedInput (const Signal& out, const Signal& in, int delay, int from, int to)
{
    for (size_t c = 0; c < out.size(); ++c)
        for (int i = from; i < to; ++i)
            if (! juce::exactlyEqual (out[c][(size_t) i], in[c][(size_t) (i - delay)]))
                return false;
    return true;
}
} // namespace

int main (int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr << "usage: TagoPitchVst3BypassTest <path/to/TagoPitch.vst3>\n";
        return 2;
    }

    const juce::ScopedJuceInitialiser_GUI juceInit;
    juce::AudioPluginFormatManager formats;
    formats.addFormat (std::make_unique<juce::VST3PluginFormat>());

    juce::OwnedArray<juce::PluginDescription> types;
    formats.getFormat (0)->findAllTypesForFile (types, juce::File::getCurrentWorkingDirectory()
                                                           .getChildFile (juce::String (argv[1])).getFullPathName());
    if (types.isEmpty())
    {
        std::cerr << "no VST3 found at " << argv[1] << "\n";
        return 2;
    }
    std::cout << types[0]->name << " " << types[0]->version << "\n";

    int failed = 0;
    for (const double sr : { 44100.0, 48000.0, 96000.0 })
        for (const int channels : { 1, 2 })
            for (const int block : { 64, 512 })
            {
                const auto snap = [&] (double seconds) { return (int) (seconds * sr) / block * block; };
                const int total = snap (1.5), on = snap (0.5), off = snap (1.0);
                const int fade = (int) (0.02 * sr);
                const auto in = makeInput (channels, total);

                const auto r = render (formats, *types[0], in, sr, block, on, off);
                const auto wet = render (formats, *types[0], in, sr, block, -1, -1);

                int late = -1;
                for (int k = 0; k <= r.latency + 16 && late < 0; ++k)
                    if (isDelayedInput (r.out, in, k, on + fade, off))
                        late = k;

                bool same = true;
                for (size_t c = 0; c < in.size(); ++c)
                    for (int i = 0; i < total; ++i)
                        if (i < on || i >= off + fade)
                            same = same && juce::exactlyEqual (r.out[c][(size_t) i], wet.out[c][(size_t) i]);

                const bool ok = r.latency > 0 && late == r.latency && same;
                failed += ok ? 0 : 1;
                std::cout << (ok ? "PASS " : "FAIL ") << (int) sr << " Hz, " << (channels == 1 ? "mono" : "stereo")
                          << ", block " << block << ": reported " << r.latency << ", bypassed signal is late by "
                          << (late < 0 ? std::string ("something else") : std::to_string (late))
                          << ", outside of bypass as if never used: " << (same ? "yes" : "no") << "\n";
            }

    std::cout << (failed == 0 ? "ALL PASS" : "FAILED") << "\n";
    return failed == 0 ? 0 : 1;
}
