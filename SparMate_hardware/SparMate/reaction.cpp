#include "reaction.h"

struct ReactionRule {
  GuardCommand command;
  Move response;
};

static const ReactionRule REACTION_MAP[] = {
  { GUARD_LEFT_HEAD,  LeftHook() },
  { GUARD_RIGHT_HEAD, RightHook() },
  { GUARD_LEFT_BODY,  LeftUpper()  },
  { GUARD_RIGHT_BODY, RightUpper()},
};

const Move* reaction_get_response(GuardCommand cmd) {
  for (const ReactionRule& rule : REACTION_MAP) {
    if (rule.command == cmd) {
      return &rule.response;
    }
  }

  return nullptr;
}
