#include "reaction.h"

Move reaction_get_response(GuardCommand cmd, bool* found) {
  struct ReactionRule {
    GuardCommand command;
    Move response;
  };

  static const ReactionRule REACTION_MAP[] = {
    { GUARD_LEFT_HEAD,  RightUpper() },
    { GUARD_RIGHT_HEAD, LeftUpper()  },
    { GUARD_LEFT_BODY,  LeftHook()   },
    { GUARD_RIGHT_BODY, RightHook()  },
  };

  for (const ReactionRule& rule : REACTION_MAP) {
    if (rule.command == cmd) {
      if (found) *found = true;
      return rule.response;
    }
  }

  if (found) *found = false;
  return END();
}
