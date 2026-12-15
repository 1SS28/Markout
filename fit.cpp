// fits the simulated market to a real stock's day: searches seven of its parameters until a
// simulated day, with no maker in it, matches seven statistics measured on the real feed
//   ./fit <targets.txt> <stock> [days] [threads, 0 for all cores] [out.params]
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "sim.h"

namespace {

constexpr int kStats = 7;
const char* kStat[kStats] = {"mean spread (ticks)", "depth at the touch (lots a side)", "mid variance per second (ticks²)",
                             "taker orders a second", "lots per taker order", "edge lost to adverse selection by 60 s",
                             "depth 1 to 5 ticks behind the touch (lots a side)"};

struct Moments {
    double m[kStats];
};

Moments measure(const Params& p, int days, int threads) {
    Quoter none;
    none.limit = 0;  // never quotes
    std::vector<DayStats> ds = run_days(p, none, 7, days, threads);
    double spread = 0, depth = 0, var = 0, takers = 0, volume = 0, edge = 0, markout = 0, behind = 0;
    for (const DayStats& d : ds) {
        spread += d.mkt_spread / days;
        depth += d.depth / days;
        behind += d.behind / days;
        var += d.mid_var / days;
        takers += d.takers;
        volume += d.volume;
        edge += d.rest_edge;
        markout += d.rest_markout;
    }
    return {{spread, depth, var, takers / (double(days) * p.steps), volume / takers, (edge - markout) / edge, behind}};
}

// squared log ratios, so every statistic counts the same whatever its scale
double loss(const Moments& a, const Moments& target) {
    double e = 0;
    for (int i = 0; i < kStats; ++i) e += std::pow(std::log(a.m[i] / target.m[i]), 2);
    return e;
}

// the seven parameters searched, each moved by a factor: rates directly, probabilities through their odds
struct Knob {
    const char* name;
    double Params::*field;
    bool probability;
};
const Knob kKnobs[] = {{"sigma", &Params::sigma, false},          {"bg_rate", &Params::bg_rate, false},
                       {"bg_offset", &Params::bg_offset, true},   {"noise_rate", &Params::noise_rate, false},
                       {"noise_size", &Params::noise_size, true}, {"inf_rate", &Params::inf_rate, false},
                       {"bg_deep", &Params::bg_deep, false}};

double moved(double x, double f, bool probability) {
    if (!probability) return x * f;
    double odds = x / (1 - x) * f;
    return odds / (1 + odds);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: fit <targets.txt> <stock> [days] [threads] [out.params]\n");
        return 1;
    }
    const char* stock = argv[2];
    int days = argc > 3 ? std::atoi(argv[3]) : 60;
    int threads = argc > 4 ? std::atoi(argv[4]) : 0;
    if (threads == 0) threads = int(std::thread::hardware_concurrency());
    const char* out = argc > 5 ? argv[5] : nullptr;

    Moments target{};
    bool found = false;
    if (FILE* f = std::fopen(argv[1], "r")) {
        char line[512], name[64];
        while (std::fgets(line, sizeof line, f)) {
            Moments m;
            if (line[0] != '#' &&
                std::sscanf(line, "%63s %lf %lf %lf %lf %lf %lf %lf", name, &m.m[0], &m.m[1], &m.m[2], &m.m[3], &m.m[4], &m.m[5],
                            &m.m[6]) == 8 &&
                !std::strcmp(name, stock)) {
                target = m;
                found = true;
            }
        }
        std::fclose(f);
    }
    if (!found) {
        std::fprintf(stderr, "no line for %s in %s\n", stock, argv[1]);
        return 1;
    }

    // the search is local, so it runs from two starts and keeps the better end: the hand-built
    // market, and a tight book that posts mostly at the innermost price with the deep group behind
    // it. the deep group starts on in both so a factor can move it
    struct Fit {
        const char* name;
        Params start, p;
        Moments first, at;
        double best = 0;
        int evals = 0;
    };
    Fit fits[2] = {{"hand-built market", Params{}, {}, {}, {}}, {"tight book", Params{}, {}, {}, {}}};
    fits[0].start.bg_deep = 0.5;
    fits[1].start.bg_offset = 0.9;
    fits[1].start.bg_deep = 1;
    for (Fit& r : fits) {
        Params p = r.start;
        r.first = r.at = measure(p, days, threads);
        r.best = loss(r.at, target);
        r.evals = 1;
        // coordinate search: try each knob up and down by a factor, keep what helps, and halve the
        // factor (in logs) once nothing does
        for (double step = 2; step > 1.01;) {
            bool moved_any = false;
            for (const Knob& k : kKnobs)
                for (double f : {step, 1 / step}) {
                    Params trial = p;
                    trial.*k.field = moved(p.*k.field, f, k.probability);
                    Moments m = measure(trial, days, threads);
                    ++r.evals;
                    if (double e = loss(m, target); e < r.best) {
                        r.best = e;
                        p = trial;
                        r.at = m;
                        moved_any = true;
                        break;
                    }
                }
            if (!moved_any) step = std::sqrt(step);
            std::fprintf(stderr, "%s: step %.3f loss %.5f\n", r.name, step, r.best);
        }
        r.p = p;
    }
    const Fit& w = fits[1].best < fits[0].best ? fits[1] : fits[0];
    const Params& p = w.p;

    std::printf("# The simulated market fitted to %s\n\n", stock);
    std::printf("Generated by `./fit %s %s %d <threads>`. Each candidate market runs %d days with no maker in it, on the "
                "same seeds, so the search sees no noise from one candidate to the next. The search moves seven parameters "
                "by factors (probabilities through their odds), keeping any move that cuts the sum of squared log ratios "
                "between simulated and real statistics. It's local, so it runs from two starts:\n\n",
                argv[1], stock, days, days);
    std::printf("| Start | loss at the start | fitted | candidates |\n");
    std::printf("|---|---:|---:|---:|\n");
    for (const Fit& r : fits)
        std::printf("| %s | %.4f | %.4f | %d |\n", r.name, loss(r.first, target), r.best, r.evals);
    std::printf("\nThe %s start ends lower and is the fit below.\n\n", w.name);
    std::printf("| Statistic | %s, 30 July 2019 | start | fitted |\n", stock);
    std::printf("|---|---:|---:|---:|\n");
    for (int i = 0; i < kStats; ++i)
        std::printf("| %s | %.3f | %.3f | %.3f |\n", kStat[i], target.m[i], w.first.m[i], w.at.m[i]);
    std::printf("\n| Parameter | start | fitted |\n");
    std::printf("|---|---:|---:|\n");
    for (const Knob& k : kKnobs) std::printf("| %s | %.4g | %.4g |\n", k.name, w.start.*k.field, p.*k.field);
    if (out) {
        FILE* f = std::fopen(out, "w");
        if (!f) {
            std::perror(out);
            return 1;
        }
        write_params(f, p);
        std::fclose(f);
    }
    return 0;
}
