#!/usr/bin/env bash
# Post Jarvis's work status or a face expression to the deskbot
# (ntfy.sh topic from ntfy_topic.txt next to this script).
# usage: jarvis_status.sh <thinking|typing|wait|done|idle> "short text"
#        jarvis_status.sh <idle|listening|thinking|talking|happy|sleepy|surprised|unimpressed|error|demo|auto> "short text"
#        jarvis_status.sh say "spoken reply for the deskbot"
# Work states drive the status band and, while the voice session is closed, the face.
# Expression names hold the face until "auto". "demo" cycles every expression.
# "say" posts a SAY: line that the deskbot speaks through the voice session.
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
TOPIC="$(tr -d ' \r\n' < "$DIR/ntfy_topic.txt")"
STATE="${1:-}"; TEXT="${2:-}"
case "$STATE" in
  say)
    curl -fsS -o /dev/null --max-time 10 -H "Content-Type: text/plain" -d "SAY: $TEXT" "https://ntfy.sh/$TOPIC"
    echo "posted: say"
    exit 0
    ;;
  thinking|typing|wait|done|idle)
    BODY="$(python3 -c 'import json,sys; print(json.dumps({"state":sys.argv[1],"text":sys.argv[2]}, ensure_ascii=False))' "$STATE" "$TEXT")"
    ;;
  listening|talking|happy|sleepy|surprised|unimpressed|error|demo|auto|offline|wake|speak|listen)
    # state=idle keeps the status band able to show the text; expr is what the face holds
    BODY="$(python3 -c 'import json,sys; print(json.dumps({"state":"idle","expr":sys.argv[1],"text":sys.argv[2]}, ensure_ascii=False))' "$STATE" "$TEXT")"
    ;;
  *) echo "usage: $0 <thinking|typing|wait|done|idle | listening|talking|happy|sleepy|surprised|unimpressed|error|demo|auto> \"text\"" >&2; exit 2;;
esac
curl -fsS -o /dev/null --max-time 10 -H "Content-Type: application/json" -d "$BODY" "https://ntfy.sh/$TOPIC"
echo "posted: $STATE"
