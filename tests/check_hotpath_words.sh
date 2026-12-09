#!/usr/bin/env bash
# SPEC M3: the hot-path headers must not mention heap or tree containers. The only allocation allowed is the reserve()
# in the Stock Directory handler and the one-time construction of the order map. (Words are matched whole, so
# new_ref and similar names do not count.)
set -u
cd "$(dirname "$0")/../include/itch" || exit 2
# `= delete;` (a deleted copy constructor) is the C++ keyword for "not copyable", not a heap delete: it is filtered out.
if grep -nwE 'new|delete|malloc|calloc|realloc|push_back|emplace_back|unordered_map|unordered_set|std::map|std::set|std::list' order_map.hpp book.hpp | grep -v '= delete;'; then
  echo "FAIL: forbidden word in a hot-path header"
  exit 1
fi
echo "ok: order_map.hpp and book.hpp are free of heap and tree container words"
