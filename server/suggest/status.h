#pragma once

#include <string_view>

namespace eos::suggest {

// What has become of a suggestion (suggestion.status; the table's CHECK lists them). SQL
// text spells these out.
inline constexpr const char* kPending = "pending";            // waits for a decision
inline constexpr const char* kAccepted = "accepted";          // applied by someone's decision
inline constexpr const char* kAutoApplied = "auto_applied";   // applied when stored: its score was high enough
inline constexpr const char* kRejected = "rejected";
inline constexpr const char* kStale = "stale";                // a rule's, which the rule no longer finds

// Whether a suggestion with this status can still be accepted or rejected.
inline bool undecided(std::string_view status) { return status == kPending || status == kStale; }

}  // namespace eos::suggest
