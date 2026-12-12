#!/bin/sh
# A stand-in for `claude` in jobrunner.py's live check: spends nothing.
# The review (--model claude-fable-*) says merge; the job commits a one-line comment in g_coop_bot.cpp.
case "$*" in
  *claude-fable*)
    printf '%s\n' '{"type":"result","subtype":"success","is_error":false,"result":"No findings.\nVERDICT: merge","total_cost_usd":0,"num_turns":1,"usage":{"input_tokens":0,"output_tokens":0}}'
    ;;
  *)
    echo "// fake_claude.sh: a comment only, no change in behaviour" >> codeJK2/game/g_coop_bot.cpp
    git add codeJK2/game/g_coop_bot.cpp >/dev/null 2>&1
    git commit -q -m "bot: a comment from fake_claude.sh (jobrunner self-test)" >/dev/null 2>&1
    printf '%s\n' '{"type":"result","subtype":"success","is_error":false,"result":"Added a comment to g_coop_bot.cpp: a fake job.","total_cost_usd":0,"num_turns":1,"usage":{"input_tokens":0,"output_tokens":0}}'
    ;;
esac
