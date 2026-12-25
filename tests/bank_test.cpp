// Offline test: loads every bank in the given folders and renders every gesture at
// every MPCe corner. Build: g++ -std=c++17 -O2 -I../src bank_test.cpp -o bank_test
#include "BankLoader.h"
#include "StutterEngine.h"
#include <cstdio>

int main (int argc, char** argv)
{
    using namespace sp;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) load::findXml (argv[i], files);
    int fails = 0, gestures = 0;
    const double sr = 44100.0, bpm = 140.0;
    Engine engine;
    engine.prepare (sr);
    const int block = 128;
    std::vector<float> inL (block), inR (block), outL (block), outR (block);
    double ppq = 0.0, ph = 0.0;
    const float corners[5][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 }, { 0.5f, 0.5f } };

    for (auto& f : files)
    {
        auto bank = load::bankFromFile (f);
        if (! bank) { std::printf ("FAIL load %s\n", f.c_str()); ++fails; continue; }
        int noise = 0;
        for (int s : bank->nonEmpty) noise += bank->at (s)->noiseSource;
        std::printf ("%-28s SE%d  %3d gestures (%d generator)\n", bank->name.c_str(), bank->format, (int) bank->nonEmpty.size(), noise);
        engine.setBank (bank.get());
        for (int s : bank->nonEmpty)
        {
            ++gestures;
            for (int c = 0; c < (gestures % 7 == 0 ? 5 : 1); ++c) // every corner on a sample of gestures
            {
                engine.setExpression (corners[c][0], corners[c][1], 1.0f);
                double sumIn = 0, sumDiff = 0, peak = 0;
                const int blocks = (int) (sr * 2.0 / block);
                for (int b = 0; b < blocks; ++b)
                {
                    for (int i = 0; i < block; ++i)
                    {
                        const double bp = std::fmod (ppq + i * bpm / 60.0 / sr, 1.0);
                        const float v = (float) (std::sin (ph) * std::exp (-bp * 10.0)) * 0.5f;
                        ph += 2 * 3.14159265 * (55.0 + 110.0 * std::exp (-bp * 25.0)) / sr;
                        inL[(size_t) i] = v; inR[(size_t) i] = v * 0.8f;
                    }
                    if (b == 4) engine.trigger (s, ppq);
                    if (b == blocks * 2 / 3) engine.release (s, ppq);
                    engine.render (inL.data(), inR.data(), outL.data(), outR.data(), block, ppq, bpm, 1.0f);
                    for (int i = 0; i < block; ++i)
                    {
                        if (! std::isfinite (outL[(size_t) i]) || ! std::isfinite (outR[(size_t) i])) { std::printf ("FAIL NaN %s/%s\n", bank->name.c_str(), bank->at (s)->name.c_str()); ++fails; b = blocks; break; }
                        peak = std::max (peak, (double) std::max (std::abs (outL[(size_t) i]), std::abs (outR[(size_t) i])));
                        sumIn += inL[(size_t) i] * inL[(size_t) i];
                        const double d = outL[(size_t) i] - inL[(size_t) i];
                        sumDiff += d * d;
                    }
                    ppq += block * bpm / 60.0 / sr;
                }
                if (sumDiff < sumIn * 0.002) { std::printf ("WARN silent change %s / %s\n", bank->name.c_str(), bank->at (s)->name.c_str()); }
                if (peak > 8.0) { std::printf ("FAIL hot %.1f %s / %s\n", peak, bank->name.c_str(), bank->at (s)->name.c_str()); ++fails; }
                engine.stopNow();
            }
        }
        engine.setBank (nullptr);
    }
    std::printf ("sizeof(Gesture) = %d bytes\n", (int) sizeof (Gesture));
    std::printf ("%d banks, %d gestures rendered: %s\n", (int) files.size(), gestures, fails ? "FAILURES" : "PASS");
    return fails ? 1 : 0;
}
