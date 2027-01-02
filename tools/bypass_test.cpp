// Bypass through the real processor: while bypassed, the input has to come out
// late by exactly the latency the plugin reports and otherwise untouched, and
// switching while audio runs must not shift, drop or replay anything.
//
// Written for the bug found in FL Studio on 02.01.2027: bypass returned the
// input at once while the host kept compensating the engine latency, so the
// vocal came 120 ms early.
//
// Usage: TagoPitchBypassTest                  run all checks, exit code 1 on failure
//        TagoPitchBypassTest render out.f32   write a fixed render that never
//                                             touches bypass, to compare builds

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "../plugin/PluginProcessor.h"

namespace
{
using Signal = std::vector<std::vector<float>>; // [channel][sample]

// 0 = a new random length for every block, as hosts do around loop points.
constexpr int blockSizes[] = { 32, 441, 512, 1024, 0 };
constexpr double sampleRates[] = { 44100.0, 48000.0, 96000.0 };
constexpr int maxBlock = 1024;
constexpr double rampSeconds = 0.02;
constexpr float testMix = 80.0f, testGainDb = 6.0f;

struct Setup
{
    double sampleRate;
    int channels;
    int block;

    std::string name() const
    {
        return std::to_string ((int) sampleRate) + " Hz, " + (channels == 1 ? "mono" : "stereo")
               + ", block " + (block == 0 ? std::string ("varying") : std::to_string (block));
    }
};

// A gliding voice-like tone plus a little noise. Never repeats, so a shifted
// or replayed stretch cannot match by accident, and smooth enough that a hard
// cut stands out. The channels differ, so a channel mix-up shows as well.
Signal makeInput (const Setup& s, int samples)
{
    std::mt19937 rng (20270102);
    std::uniform_real_distribution<float> noise (-0.0005f, 0.0005f);
    Signal x ((size_t) s.channels, std::vector<float> ((size_t) samples));
    double phase = 0.0;
    for (int i = 0; i < samples; ++i)
    {
        const double t = i / s.sampleRate;
        phase += juce::MathConstants<double>::twoPi * (180.0 + 60.0 * std::sin (1.3 * t) + 25.0 * t) / s.sampleRate;
        double v = 0.0;
        for (int h = 1; h <= 6; ++h)
            v += std::sin (h * phase) / (h * h);
        for (int c = 0; c < s.channels; ++c)
            x[(size_t) c][(size_t) i] = (float) ((c == 0 ? 0.25 : 0.17) * v) + noise (rng);
    }
    return x;
}

void setParam (TagoPitchProcessor& p, const char* id, float value)
{
    auto* param = p.apvts.getParameter (id);
    param->setValueNotifyingHost (param->convertTo0to1 (value));
}

struct Switch
{
    int atSample;
    bool bypassed;
};

struct Render
{
    Signal out;
    std::vector<int> switchedAt; // first sample of the block that saw the switch
    int latency = 0;
};

Render render (const Setup& s, const Signal& in, bool startBypassed, const std::vector<Switch>& switches,
               const std::function<void (TagoPitchProcessor&, int)>& automation = {})
{
    TagoPitchProcessor p;
    const auto set = s.channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add (set);
    layout.outputBuses.add (set);
    if (! p.setBusesLayout (layout))
        std::abort();

    // Everything away from neutral, so nothing of the effect can hide in the
    // bypassed signal.
    using namespace tagopitch::param;
    setParam (p, pitch, -5.0f);
    setParam (p, formant, 3.0f);
    setParam (p, mix, testMix);
    setParam (p, gain, testGainDb);
    setParam (p, bypass, startBypassed ? 1.0f : 0.0f);

    p.setRateAndBufferSizeDetails (s.sampleRate, maxBlock);
    p.prepareToPlay (s.sampleRate, maxBlock);

    Render r;
    r.latency = p.getLatencySamples();
    r.out = in;

    std::mt19937 rng (7);
    std::uniform_int_distribution<int> length (1, maxBlock);
    juce::MidiBuffer midi;
    size_t next = 0;
    const int total = (int) in[0].size();
    for (int pos = 0; pos < total;)
    {
        while (next < switches.size() && switches[next].atSample <= pos)
        {
            setParam (p, bypass, switches[next++].bypassed ? 1.0f : 0.0f);
            r.switchedAt.push_back (pos);
        }
        if (automation)
            automation (p, pos);

        const int n = juce::jmin (s.block == 0 ? length (rng) : s.block, total - pos);
        float* channels[2] = { r.out[0].data() + pos, s.channels > 1 ? r.out[1].data() + pos : nullptr };
        juce::AudioBuffer<float> buffer (channels, s.channels, n);
        p.processBlock (buffer, midi);
        pos += n;
    }
    return r;
}

Signal delayed (const Signal& in, int samples)
{
    Signal d = in;
    for (size_t c = 0; c < in.size(); ++c)
        for (size_t i = 0; i < in[c].size(); ++i)
            d[c][i] = i >= (size_t) samples ? in[c][i - (size_t) samples] : 0.0f;
    return d;
}

// Index of the first sample in [from, to) that is not bit-identical, or -1.
int firstDifference (const Signal& a, const Signal& b, int from, int to)
{
    for (int i = from; i < to; ++i)
        for (size_t c = 0; c < a.size(); ++c)
            if (! juce::exactlyEqual (a[c][(size_t) i], b[c][(size_t) i]))
                return i;
    return -1;
}

// jmax drops a NaN on its right-hand side, which would turn a broken output green.
double orInfinity (double v) { return std::isfinite (v) ? v : std::numeric_limits<double>::infinity(); }

float largestStep (const Signal& x, int from, int to)
{
    float step = 0.0f;
    for (const auto& ch : x)
        for (int i = juce::jmax (1, from); i < to; ++i)
            step = juce::jmax (step, (float) orInfinity (std::abs (ch[(size_t) i] - ch[(size_t) i - 1])));
    return step;
}

// The switch is a linear 20 ms ramp of mix and gain, so every sample of it can
// be computed from the two finished signals: the wet part is what is left of
// the processed signal without its gain and its dry share. A gap, old audio or
// any other path between the two shows up as an error. Returns the largest one.
float fadeError (const Signal& out, const Signal& processed, const Signal& dry, int from, int rampLength, bool toBypass)
{
    const double fullGain = juce::Decibels::decibelsToGain ((double) testGainDb), fullMix = testMix * 0.01;
    double error = 0.0;
    for (int i = 0; i < rampLength; ++i)
    {
        const double done = (i + 1.0) / rampLength;
        const double effect = toBypass ? 1.0 - done : done; // 1 = processed, 0 = bypassed
        const double m = fullMix * effect, g = 1.0 + (fullGain - 1.0) * effect;
        const auto n = (size_t) (from + i);
        for (size_t c = 0; c < out.size(); ++c)
        {
            const double d = dry[c][n];
            const double wet = (processed[c][n] / fullGain - (1.0 - fullMix) * d) / fullMix;
            error = juce::jmax (error, orInfinity (std::abs (out[c][n] - g * ((1.0 - m) * d + m * wet))));
        }
    }
    return (float) error;
}

int passed = 0, failed = 0;

void report (bool ok, const std::string& what, const std::string& detail = {})
{
    (ok ? passed : failed)++;
    if (! ok)
        std::cout << "FAIL " << what << (detail.empty() ? "" : ": " + detail) << "\n";
}

void checkSteadyBypass (const Setup& s)
{
    const auto in = makeInput (s, (int) (0.6 * s.sampleRate));
    const auto r = render (s, in, true, {});
    const int diff = firstDifference (r.out, delayed (in, r.latency), 0, (int) in[0].size());
    report (r.latency > 0, s.name() + ", latency is reported");

    // On failure, say how late the output really is.
    std::string found = "the output matches the input at no delay";
    for (int k = 0; diff >= 0 && k <= 2 * r.latency; ++k)
        if (firstDifference (r.out, delayed (in, k), k, (int) in[0].size()) < 0)
        {
            found = "the output is late by " + std::to_string (k);
            break;
        }
    report (diff < 0, s.name() + ", bypass = input late by " + std::to_string (r.latency) + " samples", found);
}

// Bypassed when playback starts and switched on later, e.g. a saved project.
void checkStartBypassed (const Setup& s)
{
    const int total = (int) (1.0 * s.sampleRate);
    const auto in = makeInput (s, total);
    const auto r = render (s, in, true, { { (int) (0.5 * s.sampleRate), false } });
    const auto wet = render (s, in, false, {}).out;
    const int diff = firstDifference (r.out, wet, r.switchedAt[0] + (int) (rampSeconds * s.sampleRate), total);
    report (diff < 0, s.name() + ", started bypassed, then on", "first difference at sample " + std::to_string (diff));
}

// One broken sample from the plugin in front must not outlive itself: not in
// the bypassed signal, and not in the engine that keeps running behind it.
void checkBrokenSample (const Setup& s, float bad, const std::string& badName)
{
    const int total = (int) (1.2 * s.sampleRate);
    auto broken = makeInput (s, total);
    auto repaired = broken;
    const int at = (int) (0.3 * s.sampleRate);
    for (int c = 0; c < s.channels; ++c)
    {
        broken[(size_t) c][(size_t) at] = bad;
        repaired[(size_t) c][(size_t) at] = 0.0f;
    }
    const auto wet = render (s, repaired, false, {}).out;
    const int ramp = (int) (rampSeconds * s.sampleRate);

    for (const bool startBypassed : { true, false })
    {
        // Broken sample while bypassed, then back on. And the other way round.
        const auto r = render (s, broken, startBypassed, { { (int) (0.7 * s.sampleRate), ! startBypassed } });
        const int diff = firstDifference (r.out, startBypassed ? wet : delayed (repaired, r.latency), r.switchedAt[0] + ramp, total);
        report (diff < 0, s.name() + ", " + badName + (startBypassed ? " while bypassed, then on" : " while on, then bypassed"),
                "first difference at sample " + std::to_string (diff));
    }
}

void checkSwitching (const Setup& s)
{
    const int total = (int) (1.6 * s.sampleRate);
    const auto in = makeInput (s, total);

    const int on = (int) (0.5 * s.sampleRate), off = (int) (1.1 * s.sampleRate);
    const auto r = render (s, in, false, { { on, true }, { off, false } });
    const auto wet = render (s, in, false, {}).out; // the same audio, never bypassed
    const auto dry = delayed (in, r.latency);

    const int onAt = r.switchedAt[0], offAt = r.switchedAt[1];
    const int ramp = (int) (rampSeconds * s.sampleRate);

    const auto expectSame = [&] (const Signal& ref, int from, int to, const char* what)
    {
        const int diff = firstDifference (r.out, ref, from, to);
        report (diff < 0, s.name() + ", " + what, "first difference at sample " + std::to_string (diff)
                                                      + ", range starts at " + std::to_string (from));
    };
    expectSame (wet, 0, onAt, "before the switch: processed signal");
    expectSame (dry, onAt + ramp, offAt, "bypassed: delayed input, right after the fade");
    expectSame (wet, offAt + ramp, total, "back on: as if bypass had never been used");

    for (const int at : { onAt, offAt })
    {
        const std::string which = at == onAt ? "switching on" : "switching off";
        const float error = fadeError (r.out, wet, dry, at, ramp, at == onAt);
        report (error < 1.0e-4f, s.name() + ", " + which + ": clean fade, no gap, no old audio",
                "off by " + std::to_string (error));

        const float normal = juce::jmax (largestStep (wet, at - ramp, at + 2 * ramp), largestStep (dry, at - ramp, at + 2 * ramp));
        const float step = largestStep (r.out, at - 1, at + ramp + 1);
        report (step <= 1.5f * normal, s.name() + ", " + which + ": no click",
                "step " + std::to_string (step) + ", the signals themselves reach " + std::to_string (normal));
    }
}

// Faster than the fade, so the ramps turn around halfway.
void checkRapidSwitching (const Setup& s)
{
    const int total = (int) (1.4 * s.sampleRate);
    const auto in = makeInput (s, total);
    for (const bool endBypassed : { true, false })
    {
        std::vector<Switch> switches;
        bool state = endBypassed;
        for (int i = 0; i < 40; ++i, state = ! state)
            switches.push_back ({ (int) ((0.9 - 0.009 * i) * s.sampleRate), state });
        std::reverse (switches.begin(), switches.end());

        const auto r = render (s, in, false, switches);
        const auto wet = render (s, in, false, {}).out;
        const int settled = r.switchedAt.back() + (int) (rampSeconds * s.sampleRate);
        const int diff = firstDifference (r.out, endBypassed ? delayed (in, r.latency) : wet, settled, total);
        report (diff < 0, s.name() + ", 40 fast switches, then " + (endBypassed ? "bypassed" : "on"),
                "first difference at sample " + std::to_string (diff));
    }
}

int writeReferenceRender (const char* path)
{
    std::ofstream file (path, std::ios::binary);
    for (const double sr : sampleRates)
        for (const int ch : { 1, 2 })
            for (const int block : blockSizes)
            {
                const Setup s { sr, ch, block };
                // Knobs move while the audio runs, so the ramps are covered too.
                const auto r = render (s, makeInput (s, (int) (1.5 * sr)), false, {}, [&] (TagoPitchProcessor& p, int pos)
                {
                    const int step = (int) (pos / (0.25 * sr));
                    setParam (p, tagopitch::param::pitch, (float) (step * 4 - 12));
                    setParam (p, tagopitch::param::formant, (float) (6 - step * 2));
                    setParam (p, tagopitch::param::mix, (float) (100 - step * 15));
                    setParam (p, tagopitch::param::gain, (float) (step * 2 - 6));
                });
                for (const auto& c : r.out)
                    file.write (reinterpret_cast<const char*> (c.data()), (std::streamsize) (c.size() * sizeof (float)));
            }
    return file.good() ? 0 : 2;
}
} // namespace

int main (int argc, char** argv)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;

    if (argc == 3 && std::string (argv[1]) == "render")
        return writeReferenceRender (argv[2]);

    for (const double sr : sampleRates)
        for (const int ch : { 1, 2 })
            for (const int block : blockSizes)
            {
                const Setup s { sr, ch, block };
                checkSteadyBypass (s);
                checkSwitching (s);
                checkRapidSwitching (s);
                checkStartBypassed (s);
                checkBrokenSample (s, std::numeric_limits<float>::quiet_NaN(), "NaN");
                checkBrokenSample (s, std::numeric_limits<float>::infinity(), "Inf");
            }

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
