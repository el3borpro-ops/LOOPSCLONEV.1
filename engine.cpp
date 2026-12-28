// LOOPS CLONE engine v0.1 - onset detection, variation clustering, WAV + MIDI export
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
namespace fs = std::filesystem;
using Buf = std::vector<float>;
struct Audio { int sr = 0, ch = 0; Buf x; size_t frames() const { return x.size() / ch; } };

static uint32_t le(const uint8_t* p, int n) { uint32_t v = 0; for (int i = 0; i < n; ++i) v |= uint32_t(p[i]) << (8 * i); return v; }

Audio readWav(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
    if (d.size() < 12 || memcmp(d.data(), "RIFF", 4) || memcmp(&d[8], "WAVE", 4)) throw std::runtime_error("No es un WAV valido");
    Audio a; int fmt = 0, bits = 0;
    for (size_t p = 12; p + 8 <= d.size();) {
        size_t n = std::min<size_t>(le(&d[p + 4], 4), d.size() - p - 8); const uint8_t* c = &d[p + 8];
        if (!memcmp(&d[p], "fmt ", 4) && n >= 16) {
            fmt = le(c, 2); a.ch = le(c + 2, 2); a.sr = le(c + 4, 4); bits = le(c + 14, 2);
            if (fmt == 0xFFFE && n >= 40) fmt = le(c + 24, 2);
        } else if (!memcmp(&d[p], "data", 4)) {
            bool ok = (fmt == 1 && (bits == 16 || bits == 24 || bits == 32)) || (fmt == 3 && bits == 32);
            if (!ok || a.ch < 1 || a.sr < 8000) throw std::runtime_error("Formato WAV no soportado");
            int b = bits / 8;
            for (size_t i = 0; i + b <= n; i += b) {
                uint32_t u = le(c + i, b); float s;
                if (fmt == 3) memcpy(&s, &u, 4);
                else s = float(int32_t(u << (32 - bits)) / 2147483648.0);
                a.x.push_back(std::isfinite(s) ? s : 0.f);
            }
            a.x.resize(a.x.size() / a.ch * a.ch);
        }
        p += 8 + n + (n & 1);
    }
    if (a.x.empty()) throw std::runtime_error("WAV sin audio");
    return a;
}

static void put(std::ofstream& f, uint32_t v, int n) { for (int i = 0; i < n; ++i) f.put(char(v >> (8 * i))); }
void writeWav(const fs::path& p, const Audio& a, int bits) {
    std::ofstream f(p, std::ios::binary); int b = bits / 8; uint32_t n = uint32_t(a.x.size() * b);
    f << "RIFF"; put(f, 36 + n + (n & 1), 4); f << "WAVEfmt "; put(f, 16, 4); put(f, bits == 32 ? 3 : 1, 2);
    put(f, a.ch, 2); put(f, a.sr, 4); put(f, a.sr * a.ch * b, 4); put(f, a.ch * b, 2); put(f, bits, 2); f << "data"; put(f, n, 4);
    for (float s : a.x) {
        uint32_t u;
        if (bits == 32) memcpy(&u, &s, 4);
        else { double m = double(1u << (bits - 1)); u = uint32_t(int32_t(std::clamp(std::round(s * m), -m, m - 1))); }
        put(f, u, b);
    }
    if (n & 1) f.put(0);
}

std::vector<size_t> onsets(const Buf& m, int sr) {
    const size_t hop = 256; size_t n = m.size() / hop; Buf env(n), flux(n);
    for (size_t i = 0; i < n; ++i) {
        double e = 0, h = 0;
        for (size_t j = i * hop; j < (i + 1) * hop; ++j) { e += m[j] * m[j]; float d = j ? m[j] - m[j - 1] : 0; h += d * d; }
        env[i] = float(std::log1p(1000 * std::sqrt(e / hop)) + std::log1p(1000 * std::sqrt(h / hop)));
        flux[i] = std::max(0.f, env[i] - (i ? env[i - 1] : 0.f));
    }
    std::vector<size_t> out; size_t gap = size_t(0.05 * sr);
    for (size_t i = 0; i < n; ++i) {
        bool peak = flux[i] > 0.6f;
        for (size_t k = i > 3 ? i - 3 : 0; k < std::min(n, i + 4); ++k) if (flux[k] > flux[i]) peak = false;
        if (!peak) continue;
        size_t a = i ? (i - 1) * hop : 0, b = std::min(m.size(), (i + 3) * hop); float top = 0;
        for (size_t j = a; j < b; ++j) top = std::max(top, std::fabs(m[j]));
        if (top < 0.01f) continue;
        while (a < b && std::fabs(m[a]) < 0.15f * top) ++a;
        if (out.empty() || a >= out.back() + gap) out.push_back(a);
    }
    return out;
}

struct Hit { size_t start, end; float peak; std::string type; int group = 0; };

std::string classify(const Buf& s, int sr) {
    double lp = 0, hp = 0, prev = 0, lo = 0, hi = 0, all = 1e-12; size_t n = std::min(s.size(), size_t(sr / 5));
    double al = 1 - std::exp(-2 * M_PI * 150 / sr), ah = std::exp(-2 * M_PI * 6000 / sr);
    for (size_t i = 0; i < n; ++i) {
        lp += al * (s[i] - lp); hp = ah * hp + (1 + ah) / 2 * (s[i] - prev); prev = s[i];
        lo += lp * lp; hi += hp * hp; all += double(s[i]) * s[i];
    }
    if (lo / all > 0.5) return "kick";
    if (hi / all > 0.45) {
        double tail = 0; for (size_t i = sr / 10; i < n; ++i) tail += double(s[i]) * s[i];
        return tail / all > 0.08 ? "open_hat" : "closed_hat";
    }
    return hi / all > 0.08 ? "snare_clap" : "perc";
}

// normalised cross-correlation, +-3 ms lag, first 80 ms
double similarity(const Buf& a, const Buf& b, int sr) {
    int n = int(std::min({a.size(), b.size(), size_t(sr * 0.08)})), L = sr * 3 / 1000; double best = 0;
    for (int lag = -L; lag <= L; ++lag) {
        double ab = 0, aa = 0, bb = 0;
        for (int i = std::max(0, -lag); i < n && i + lag < n; ++i) { double x = a[i], y = b[i + lag]; ab += x * y; aa += x * x; bb += y * y; }
        if (aa > 0 && bb > 0) best = std::max(best, ab / std::sqrt(aa * bb));
    }
    return best;
}

double estimateBpm(const std::vector<Hit>& h, int sr) {
    double best = 0, bpm = 120;
    for (double t = 70; t <= 180; t += 0.5) {
        double step = sr * 60 / t / 4, re = 0, im = 0;
        for (auto& x : h) { double p = 2 * M_PI * x.start / step; re += std::cos(p); im += std::sin(p); }
        // slight preference for common tempos resolves half/double ambiguity
        double score = std::hypot(re, im) * std::exp(-0.5 * std::pow(std::log2(t / 110), 2));
        if (score > best) { best = score; bpm = t; }
    }
    return bpm;
}

static void vlq(std::string& s, uint32_t v) { std::string t(1, char(v & 127)); while (v >>= 7) t.insert(t.begin(), char((v & 127) | 128)); s += t; }
void writeMidi(const fs::path& p, const std::vector<Hit>& h, int sr, double bpm, float top, const std::string& only = "") {
    struct Ev { uint32_t t; int on, note, vel; }; std::vector<Ev> ev;
    for (auto& x : h) if (only.empty() || x.type == only) {
        uint32_t t = uint32_t(std::llround(double(x.start) / sr * bpm / 60 * 960));
        int v = std::clamp(int(std::lround(127 * x.peak / top)), 1, 127);
        ev.push_back({t, 1, 36 + x.group, v}); ev.push_back({t + 60, 0, 36 + x.group, 0});
    }
    std::sort(ev.begin(), ev.end(), [](auto& a, auto& b) { return a.t != b.t ? a.t < b.t : a.on < b.on; });
    std::string tr; uint32_t us = uint32_t(std::llround(60e6 / bpm)), last = 0;
    vlq(tr, 0); tr += {char(0xFF), 0x51, 3, char(us >> 16), char(us >> 8), char(us)};
    for (auto& e : ev) { vlq(tr, e.t - last); last = e.t; tr += {char(e.on ? 0x99 : 0x89), char(e.note), char(e.vel)}; }
    vlq(tr, 0); tr += {char(0xFF), 0x2F, 0};
    std::ofstream f(p, std::ios::binary);
    f.write("MThd\0\0\0\6\0\0\0\1\3\xC0MTrk", 18);
    for (int i = 3; i >= 0; --i) f.put(char(tr.size() >> (8 * i)));
    f << tr;
}

#ifdef LOOPS_PLUGIN
#define ARGPATH(s) fs::u8path(s)
#else
#define ARGPATH(s) fs::path(s)
#endif
int main(int argc, char** argv) try {
    if (argc < 3) { std::cerr << "Uso: loopsclone entrada.wav carpeta_salida [16|24|32]\n"; return 1; }
    int bits = argc > 3 ? std::stoi(argv[3]) : 24;
    if (bits != 16 && bits != 24 && bits != 32) throw std::runtime_error("Bits: 16, 24 o 32");
    Audio a = readWav(ARGPATH(argv[1])); fs::path out = ARGPATH(argv[2]); fs::create_directories(out);
    Buf m(a.frames());
    for (size_t i = 0; i < m.size(); ++i) { for (int c = 0; c < a.ch; ++c) m[i] += a.x[i * a.ch + c]; m[i] /= a.ch; }
    auto on = onsets(m, a.sr);
    if (on.empty()) throw std::runtime_error("No se detectaron golpes");
    std::vector<Hit> hits; std::vector<Buf> reps; std::vector<size_t> repHit; std::map<std::string, int> count;
    std::vector<std::string> names; float top = 0;
    size_t pre = a.sr / 500;
    for (size_t i = 0; i < on.size(); ++i) {
        size_t s = on[i] > pre ? on[i] - pre : 0;
        size_t next = i + 1 < on.size() ? on[i + 1] - std::min(on[i + 1], pre) : m.size();
        Hit h{s, std::min(next, s + size_t(a.sr * 1.5)), 0, ""};
        Buf seg(m.begin() + h.start, m.begin() + h.end);
        for (float v : seg) h.peak = std::max(h.peak, std::fabs(v));
        h.type = classify(seg, a.sr); top = std::max(top, h.peak);
        size_t g = 0;
        while (g < reps.size() && !(hits[repHit[g]].type == h.type && similarity(seg, reps[g], a.sr) > 0.93)) ++g;
        h.group = int(g);
        if (g == reps.size()) {
            reps.push_back(seg); repHit.push_back(i);
            int k = ++count[h.type];
            names.push_back(h.type + "_" + (k < 10 ? "0" : "") + std::to_string(k));
        }
        hits.push_back(h);
    }
    if (reps.size() > 92) throw std::runtime_error("Demasiadas variaciones: usa un loop de bateria aislada");
    for (size_t g = 0; g < reps.size(); ++g) {
        const Hit& h = hits[repHit[g]];
        Audio c{a.sr, a.ch, Buf(a.x.begin() + h.start * a.ch, a.x.begin() + h.end * a.ch)};
        size_t fade = std::min(c.frames(), size_t(a.sr * 3 / 1000));
        for (size_t i = 0; i < fade; ++i) for (int k = 0; k < c.ch; ++k) c.x[(c.frames() - 1 - i) * c.ch + k] *= float(i) / fade;
        writeWav(out / (names[g] + ".wav"), c, bits);
    }
    double bpm = estimateBpm(hits, a.sr);
    writeMidi(out / "completo.mid", hits, a.sr, bpm, top);
    for (auto& [type, n] : count) writeMidi(out / (type + ".mid"), hits, a.sr, bpm, top, type);
    std::ofstream map(out / "mapa_notas.txt");
    for (size_t g = 0; g < names.size(); ++g) map << 36 + g << " " << names[g] << "\n";
    std::cout << "Golpes: " << hits.size() << "  Sonidos: " << names.size() << "  BPM: " << bpm << "\n";
    for (auto& n : names) std::cout << "  " << n << "\n";
    return 0;
} catch (const std::exception& e) { std::cerr << "Error: " << e.what() << "\n"; return 2; }
