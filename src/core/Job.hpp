#pragma once

#include <atomic>
#include <cstdint>
#include <stdexcept>

namespace launcher {

class JobControl {
public:
    void SetTotal(std::uint64_t total) { total_ = total; }
    void Advance(std::uint64_t amount) { done_ += amount; }
    void Cancel() { cancelled_ = true; }

    // A task done in steps (extract, then compare): which step it is on and that step's
    // own amount, so the progress shows real sizes. name: a fixed text, marked with N()
    // for translation. Total and Done stay the whole task's.
    void BeginStep(int number, int count, const char* name, std::uint64_t total) {
        stepStart_ = done_.load();
        stepTotal_ = total;
        stepName_ = name;
        stepCount_ = count;
        stepNumber_ = number;
    }

    std::uint64_t Total() const { return total_; }
    std::uint64_t Done() const { return done_; }
    bool Cancelled() const { return cancelled_; }

    int StepNumber() const { return stepNumber_; }  // 0: no steps
    int StepCount() const { return stepCount_; }
    const char* StepName() const { return stepName_; }
    std::uint64_t StepTotal() const { return stepTotal_; }
    std::uint64_t StepDone() const {
        const auto done = done_.load();
        const auto start = stepStart_.load();
        return done > start ? done - start : 0;
    }

private:
    std::atomic<std::uint64_t> total_ = 0;
    std::atomic<std::uint64_t> done_ = 0;
    std::atomic<bool> cancelled_ = false;
    std::atomic<int> stepNumber_ = 0;
    std::atomic<int> stepCount_ = 0;
    std::atomic<const char*> stepName_ = "";
    std::atomic<std::uint64_t> stepStart_ = 0;
    std::atomic<std::uint64_t> stepTotal_ = 0;
};

class Cancelled : public std::runtime_error {
public:
    Cancelled() : std::runtime_error("cancelled") {}
};

inline void ThrowIfCancelled(const JobControl& control) {
    if (control.Cancelled()) throw Cancelled();
}

}
