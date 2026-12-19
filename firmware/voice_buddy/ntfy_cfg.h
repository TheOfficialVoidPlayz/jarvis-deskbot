#pragma once
// Resolve the ntfy topic: ntfy_topic.h (from gen_topic.py) wins, otherwise NTFY_TOPIC_S in secrets.h.
// The topic is never logged. An empty topic means the feed and spoken SAY replies stay off.
#include "secrets.h"
#if __has_include("ntfy_topic.h")
#include "ntfy_topic.h"
#endif
#ifndef NTFY_TOPIC_S
#define NTFY_TOPIC_S ""
#endif
#ifndef NTFY_TOPIC
#define NTFY_TOPIC NTFY_TOPIC_S
#endif

static inline bool ntfyTopicSet() { return NTFY_TOPIC[0] != 0; }
