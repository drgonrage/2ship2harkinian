#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include "z64math.h"

// Position history for one remote player or actor. Packets are ordered, but several
// 20 Hz updates can arrive together in a single game frame.
class RemoteMotion {
    struct Sample {
        Vec3f pos;
        int64_t time;
    };

    static constexpr int64_t Tick = 50;
    static constexpr int Capacity = 6;
    Sample samples[Capacity]{};
    int count = 0;
    int64_t received = 0;
    float delay = Tick;

    static float DistanceSquared(const Vec3f& a, const Vec3f& b) {
        float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
        return x * x + y * y + z * z;
    }

    static Vec3f Blend(const Vec3f& a, const Vec3f& b, float t) {
        return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };
    }

  public:
    static int64_t Now() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    void Push(const Vec3f& pos, int64_t now) {
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
            return;
        }
        int64_t gap = now - received;
        if (count && (gap > 300 || gap < 0 || DistanceSquared(samples[count - 1].pos, pos) > 300 * 300)) {
            count = 0;
        }
        received = now;
        if (!count) {
            samples[count++] = { pos, now };
            delay = Tick;
            return;
        }

        // Follow the sender's cadence. A bounded clock correction absorbs drift
        // without assigning the same time to every packet in a burst.
        int64_t next = samples[count - 1].time + Tick;
        next += std::clamp<int64_t>((now - next) / 8, -5, 5);
        next = std::clamp<int64_t>(next, now - 150, now + 25);
        int64_t limit = next - 40;
        for (int i = count - 1; i >= 0 && samples[i].time > limit; --i) {
            samples[i].time = limit;
            limit -= 40;
        }
        if (count == Capacity) {
            std::move(samples + 1, samples + count, samples);
            --count;
        }
        samples[count++] = { pos, next };
        float jitter = (float)std::min<int64_t>(60, std::abs(gap - Tick));
        delay += (Tick + jitter - delay) * 0.15f;
    }

    Vec3f Position(const Vec3f& from, const Vec3f& latest, int64_t now, int travelMs = 0) const {
        if (DistanceSquared(from, latest) > 300 * 300 || count == 1) {
            return latest;
        }
        if (!count) {
            // Carried and frozen actors keep their original correction.
            return Blend(from, latest, 0.6f);
        }
        // Fast rolling hazards can cover more than a player's width while
        // buffered. Project them from the latest sample for their transit time.
        int64_t time = travelMs ? now + travelMs : now - (int64_t)delay;
        Vec3f target = samples[0].pos;
        if (time > samples[0].time) {
            int i = 1;
            while (i < count - 1 && samples[i].time < time) {
                ++i;
            }
            const Sample& a = samples[i - 1];
            const Sample& b = samples[i];
            float dt = (float)(b.time - a.time);
            if (time <= b.time) {
                target = Blend(a.pos, b.pos, (float)(time - a.time) / dt);
            } else {
                // Estimate velocity from actual displacement (actor.speed often
                // omits vertical or scripted movement). Stop on a long outage.
                float ahead = (float)std::min<int64_t>(time - b.time, 75 + travelMs);
                float fade = std::clamp((700 - (now - received)) / 400.0f, 0.0f, 1.0f);
                target = Blend(a.pos, b.pos, 1.0f + ahead * fade / dt);
            }
        }
        // Bound the error near fast actors. Ease back after a prediction misses.
        float distanceSq = DistanceSquared(target, latest);
        float limit = 24.0f + 0.5f * travelMs;
        if (distanceSq > limit * limit) {
            target = Blend(latest, target, limit / std::sqrt(distanceSq));
        }
        return Blend(from, target, 0.8f);
    }
};
