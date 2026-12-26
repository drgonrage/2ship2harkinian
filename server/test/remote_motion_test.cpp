// c++ -std=c++20 -Imm/include -Ilibultraship/include server/test/remote_motion_test.cpp -o /tmp/motion && /tmp/motion
#include "../../mm/2s2h/Network/MMOnline/RemoteMotion.h"
#include <cassert>
#include <cstdio>

// Walk five units per tick. Deliver several positions in one tick, then none
// until the next batch. Compare each displayed step with the steady walk.
static void CheckBursts(int batch) {
    RemoteMotion motion;
    Vec3f shown{}, latest{};
    float oldPlayer = 0, oldActor = 0;
    float error = 0, playerError = 0, actorError = 0;
    for (int tick = 0; tick < 150; ++tick) {
        int now = tick * 50;
        if (tick % batch == 0) {
            for (int sample = std::max(0, tick - batch + 1); sample <= tick; ++sample) {
                latest.x = sample * 5.0f;
                motion.Push(latest, now);
            }
        }
        // The game processes incoming packets after the actors update.
        Vec3f next = motion.Position(shown, latest, now + 50);
        float playerStep = (latest.x - oldPlayer) * 0.5f;
        float actorStep = (latest.x - oldActor) * 0.6f;
        if (tick >= 20) {
            assert(next.x > shown.x);
            error += std::abs(next.x - shown.x - 5);
            playerError += std::abs(playerStep - 5);
            actorError += std::abs(actorStep - 5);
        }
        shown = next;
        oldPlayer += playerStep;
        oldActor += actorStep;
    }
    printf("%d ms batches: mean absolute step error %.3f, previous player %.3f, previous actor %.3f\n",
           batch * 50, error / 130, playerError / 130, actorError / 130);
    if (batch == 1) {
        assert(error < 0.01f);
    } else {
        assert(error < std::min(playerError, actorError) * 0.5f);
    }
}

int main() {
    for (int batch = 1; batch <= 5; ++batch) {
        CheckBursts(batch);
    }

    RemoteMotion motion;
    Vec3f start{ 0, 0, 0 }, end{ 0, 10, -5 };
    motion.Push(start, 0);
    motion.Push(end, 50);
    Vec3f middle = motion.Position(start, end, 75);
    assert(middle.y > 0 && middle.y < 10 && middle.z == -middle.y / 2);
    Vec3f projected = motion.Position(end, end, 175);
    assert(projected.y > end.y && projected.y <= 25);
    assert(motion.Position(end, end, 250).y == projected.y);
    assert(motion.Position(end, end, 900).y == end.y);

    // A fast descent at 20 Hz. With 150 ms of transit, the boulder has
    // travelled three more ticks when its latest position arrives.
    RemoteMotion slope;
    Vec3f latest{ 10, 80, 0 };
    slope.Push({ 0, 100, 0 }, 0);
    slope.Push(latest, 50);
    Vec3f rolling = slope.Position(latest, latest, 50, 150);
    assert(rolling.x > 30 && rolling.x <= 40 && rolling.y < 40 && rolling.y >= 20);
    assert(slope.Position(latest, latest, 900, 150).y == latest.y);

    // A large move and a long interruption both start fresh.
    Vec3f warp{ 900, 0, 0 };
    motion.Push(warp, 100);
    assert(motion.Position(end, warp, 101).x == warp.x);
    Vec3f resumed{ 850, 0, 0 };
    motion.Push(resumed, 900);
    assert(motion.Position(warp, resumed, 901).x == resumed.x);
    for (int i = 0; i < 20; ++i) {
        motion.Push(resumed, 950);
    }
    assert(motion.Position(resumed, resumed, 990).x == resumed.x);
}
