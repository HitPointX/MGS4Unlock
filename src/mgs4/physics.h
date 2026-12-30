#pragma once

namespace mgs4
{
    // Holds rigid-body physics to its own fixed step above 60 fps.
    //
    // The world is stepped with whatever frame time it is handed. A constraint
    // solver run with a step a quarter of the size it was tuned for does not
    // simply advance more finely: it converges differently, and small linked
    // bodies such as pendants and chains lose their damping and jitter.
    //
    // The world carries the step it was tuned for, so this accumulates real
    // time and releases it in whole multiples of that step.
    bool InstallPhysicsTiming();

    void LogPhysicsCounters(double intervalSeconds);
} // namespace mgs4
