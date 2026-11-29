#ifndef FELSORIA_RESURRECTION_RECOVERY_POLICY_H
#define FELSORIA_RESURRECTION_RECOVERY_POLICY_H

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace FelsoriaResurrectionRecovery
{
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using Seconds = std::chrono::seconds;

struct Settings
{
    bool enabled = false;
    bool preferSameZone = true;
    bool avoidPlayers = true;
    bool campProtection = false;
    bool debug = false;
    unsigned timeout = 120;
    unsigned interval = 5;
    unsigned attempts = 3;
    unsigned cooldown = 300;
    unsigned campDeaths = 3;
    unsigned campWindow = 300;
};

struct Point
{
    float x, y, z;

    float DistanceSq(Point const& other) const
    {
        float const dx = x - other.x, dy = y - other.y, dz = z - other.z;
        return dx * dx + dy * dy + dz * dz;
    }
};

enum class Activity : std::uint8_t { Idle, Travel, Pursuit };
struct Intent
{
    Point target{};
    std::uint64_t key = 0;
    Activity activity = Activity::Idle;
};

enum class Decision : std::uint8_t { Wait, Resume, Cancel, Probe, Relocate };

class Monitor
{
public:
    Monitor(Time now, Settings const& cfg, Point graveyard, bool camp)
        : started(now), grave(graveyard), nextSample(now + Seconds(cfg.interval)), deadline(now + Seconds(cfg.timeout)),
          lastProgress(now), campCycle(camp) {}

    bool Due(Time now) const { return now >= nextSample; }

    void Deferred(Time now, Settings const& cfg)
    {
        nextSample = now + Seconds(cfg.interval);
        sampleCount = sampleIndex = streak = 0;
        lastProgress = now;
        failureWindows = 0;
        lastFailure = Time{};
        terrainSamples = 0;
        previousIntent = {};
    }

    void RecordFailure(Time now, Settings const& cfg, std::uint32_t reason)
    {
        lastPathReason = reason;
        if (!failureWindows || now - lastFailure >= Seconds(cfg.interval))
        {
            if (!failureWindows || now - lastFailure > Seconds(35))
                failureWindows = 0;
            if (failureWindows < 255)
                ++failureWindows;
            lastFailure = now;
        }
    }

    Decision Sample(Time now, Settings const& cfg, Point position, Intent const& intent,
        bool unsafeTerrain, bool visitedObjective)
    {
        nextSample = now + Seconds(cfg.interval);
        if (unsafeTerrain)
            ++terrainSamples;
        else
            terrainSamples = 0;

        if (visitedObjective)
        {
            lastProgress = now;
            if (objectives < 2)
                ++objectives;
            if (objectives >= 2)
                sawProgress = true;
        }

        bool const sameIntent = intent.activity != Activity::Idle && previousIntent.activity == intent.activity &&
            intent.key == previousIntent.key && intent.target.DistanceSq(previousIntent.target) < 25.0f;
        if (sameIntent && position.DistanceSq(previousPosition) >= 1.0f &&
            position.DistanceSq(intent.target) + 9.0f < previousPosition.DistanceSq(intent.target))
        {
            if (!streak)
                approachStart = previousPosition;
            if (++streak >= 2 && position.DistanceSq(approachStart) >= 18.0f * 18.0f)
            {
                lastProgress = now;
                sawProgress = true;
            }
        }
        else
            streak = 0;

        if (previousIntent.activity != Activity::Idle && intent.activity != Activity::Idle &&
            previousIntent.key != intent.key && !streak)
        {
            if (now - lastSwitch > Seconds(25))
                switches = 0;
            ++switches;
            lastSwitch = now;
        }
        previousIntent = intent;
        previousPosition = position;
        samples[sampleIndex] = position;
        sampleIndex = (sampleIndex + 1) % samples.size();
        if (sampleCount < samples.size())
            ++sampleCount;

        if (now < deadline || now < retryAfter)
            return Decision::Wait;
        if (attempts >= cfg.attempts)
            return Decision::Cancel;

        bool const stalled = now - lastProgress >= Seconds(campCycle ? 25 : 35) && sampleCount >= 4;
        if (!stalled)
            return sawProgress && (objectives >= 2 || !IsLocal(position, 24.0f)) ? Decision::Resume : Decision::Wait;

        bool const repeatedFailures = failureWindows >= 2 && now - lastFailure <= Seconds(35);
        bool const narrow = IsLocal(position, 32.0f);
        bool const swapping = switches >= 3 && now - lastSwitch <= Seconds(25);
        if (terrainSamples >= 3 || (repeatedFailures && (narrow || swapping ||
            position.DistanceSq(grave) < 28.0f * 28.0f || sawProgress)))
            return Decision::Relocate;
        if (narrow || repeatedFailures || swapping)
            return Decision::Probe;
        return Decision::Cancel;
    }

    bool IsLocal(Point const& point, float radius) const
    {
        if (sampleCount < 4)
            return false;
        for (std::size_t n = 0; n < sampleCount; ++n)
            if (samples[n].DistanceSq(point) > radius * radius)
                return false;
        return true;
    }

    bool IsVisited(Point const& point, float radius) const
    {
        for (std::size_t n = 0; n < sampleCount; ++n)
            if (samples[n].DistanceSq(point) < radius * radius)
                return true;
        return false;
    }

    void Attempt(Time now)
    {
        ++attempts;
        retryAfter = now + Seconds(15);
    }

    Time const started;
    Point const grave;
    unsigned attempts = 0;
    unsigned failureWindows = 0;
    unsigned terrainSamples = 0;
    std::uint32_t lastPathReason = 0;

private:
    Time nextSample, deadline, lastProgress;
    Time lastFailure{}, lastSwitch{}, retryAfter{};
    std::array<Point, 6> samples{};
    Intent previousIntent{};
    Point previousPosition{}, approachStart{};
    std::size_t sampleCount = 0, sampleIndex = 0;
    unsigned streak = 0, switches = 0, objectives = 0;
    bool const campCycle;
    bool sawProgress = false;
};

class CampHistory
{
public:
    bool Record(Time now, Settings const& cfg, std::uint32_t map, std::uint32_t instance,
        Point grave, Point death)
    {
        if (!cfg.campProtection)
            return false;
        if (map != lastMap || instance != lastInstance || grave.DistanceSq(lastGrave) > 15.0f * 15.0f)
        {
            used = 0;
            lastMap = map;
            lastInstance = instance;
            lastGrave = grave;
        }
        if (death.DistanceSq(grave) > 65.0f * 65.0f)
            return false;
        std::size_t recent = 0;
        for (std::size_t n = 0; n < used; ++n)
            if (now - deaths[n] <= Seconds(cfg.campWindow))
                deaths[recent++] = deaths[n];
        if (recent == deaths.size())
        {
            for (std::size_t n = 1; n < recent; ++n)
                deaths[n - 1] = deaths[n];
            --recent;
        }
        deaths[recent++] = now;
        used = recent;
        return used >= cfg.campDeaths;
    }

private:
    std::array<Time, 10> deaths{};
    Point lastGrave{};
    std::uint32_t lastMap = 0, lastInstance = 0;
    std::size_t used = 0;
};
}

#endif
