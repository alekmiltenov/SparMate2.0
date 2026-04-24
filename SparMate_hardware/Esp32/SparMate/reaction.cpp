#include "reaction.h"

Move reaction_get_response(GuardCommand cmd, bool* found) {
  if (found) *found = true;

  switch (cmd) {
    case GUARD_LEFT_HEAD:
      return (random(0, 2) == 0) ? Jab() : LeftHook();

    case GUARD_RIGHT_HEAD:
      return (random(0, 2) == 0) ? Cross() : RightHook();

    case GUARD_LEFT_BODY:
      return LeftUpper();

    case GUARD_RIGHT_BODY:
      return RightUpper();

    default:
      if (found) *found = false;
      return END();
  }
}
