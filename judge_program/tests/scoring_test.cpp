#include "judge/scoring.hpp"

#include <cassert>
#include <iostream>

int main() {
  {
    judge::Scorer scorer;
    for (int i = 0; i < 60; ++i) scorer.record(i < 50);
    assert(scorer.points() == 1);
  }
  {
    judge::Scorer scorer;
    for (int i = 0; i < 60; ++i) scorer.record(i < 49);
    assert(scorer.points() == 0);
  }
  {
    // The first fixed block fails with 49/60, but frames 1..60 form a valid
    // sliding window with 50 correct answers.
    judge::Scorer scorer;
    judge::ScoreUpdate update;
    for (int i = 0; i < 11; ++i) update = scorer.record(false);
    for (int i = 0; i < 49; ++i) update = scorer.record(true);
    assert(scorer.points() == 0);
    update = scorer.record(true);
    assert(update.point_awarded);
    assert(update.window_start_frame == 1);
    assert(update.window_end_frame == 60);
    assert(update.window_correct == 50);

    // A second point cannot reuse any frame from the awarded window.
    for (int i = 0; i < 59; ++i) scorer.record(true);
    assert(scorer.points() == 1);
    update = scorer.record(true);
    assert(update.point_awarded);
    assert(update.window_start_frame == 61);
    assert(update.window_end_frame == 120);
    assert(scorer.points() == 2);
  }
  {
    judge::Scorer scorer;
    judge::ScoreUpdate update;
    for (int i = 0; i < 900; ++i) update = scorer.record(true);
    assert(scorer.points() == 15);
    assert(scorer.door_credits() == 1);
    assert(update.door_credit_awarded);

    for (int i = 0; i < 900; ++i) update = scorer.record(true);
    assert(scorer.points() == 30);
    assert(scorer.door_credits() == 2);
    assert(update.door_credit_awarded);
    assert(scorer.use_door_credit());
    assert(scorer.use_door_credit());
    assert(!scorer.use_door_credit());
  }
  {
    judge::Scorer scorer;
    for (int i = 0; i < 899; ++i) scorer.record(true);
    scorer.record(false);
    for (int i = 0; i < 899; ++i) scorer.record(true);
    assert(scorer.door_credits() == 0);
    scorer.record(true);
    assert(scorer.door_credits() == 1);
  }
  std::cout << "scoring tests passed\n";
}
